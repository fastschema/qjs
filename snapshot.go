package qjs

import (
	"bytes"
	"errors"
	"fmt"

	"github.com/tetratelabs/wazero/api"
)

// Snapshot holds the state of a runtime: its global objects, modules and settings.
// Creating a runtime from a snapshot is much faster than creating a new one and
// running the same scripts again. A snapshot can be used by several goroutines.
//
// Go functions that scripts can call are part of the state, so all runtimes of the
// snapshot call the same Go function. It must use This.Context, not the context of the
// runtime that the snapshot was made of.
//
// Files that scripts have opened and Go functions that still run are not part of it.
type Snapshot struct {
	option Option
	host   *host

	// size is the size of the WASM memory. The state starts at offset.
	size, offset uint32
	// parts holds the memory without the pages that only contain zeros.
	parts []memoryPart

	handle, context, global uint64
	registryID              uint64
	proxies                 map[uint64]any
}

type memoryPart struct {
	offset uint32
	data   []byte
}

// snapshotPage is the size of the blocks that are checked for zeros.
const snapshotPage = 4096

const wasmPageSize = 64 << 10

var zeroPage [snapshotPage]byte

// snapshotSpareMemory is the memory that a runtime of a snapshot can use before its
// WASM memory must grow. The memory can not be used again after that, because it can
// not shrink.
const snapshotSpareMemory = 1 << 20

// Snapshot returns the state of the runtime, which can still be used after that. It
// waits until other goroutines do not use the runtime. It can not be called while a
// script runs, such as by a Go function that the script has called.
func (r *Runtime) Snapshot() (*Snapshot, error) {
	return r.snapshotWith(snapshotSpareMemory)
}

func (r *Runtime) snapshotWith(spareMemory uint64) (_ *Snapshot, err error) {
	defer recoverFailure(nil, &err)

	r.begin()
	defer r.end()

	if r.gate.depth != 1 {
		return nil, errors.New("can not create a snapshot while a script runs")
	}

	if r.host != nil || r.instance.module.ExportedFunction("QJS_PrepareSnapshot") == nil {
		return nil, errors.New("snapshots need the QuickJS module of this package and " +
			"can not be used with DisableBuildCache or ProxyFunction")
	}

	r.freeUnreachableHeld()

	s := &Snapshot{
		option:     r.option,
		host:       r.instance.host,
		offset:     uint32(r.exec("QJS_PrepareSnapshot", r.handle.raw, spareMemory)),
		handle:     r.handle.raw,
		context:    r.context.handle.raw,
		global:     r.context.global.Raw(),
		registryID: r.context.registryID,
		proxies:    r.registry.copyProxies(),
	}

	s.size = r.mem.mem.Size()

	memory, ok := r.mem.mem.Read(0, s.size)
	if !ok {
		return nil, ErrIndexOutOfRange
	}

	s.copyMemory(memory)

	return s, nil
}

// New creates a runtime with the state and the options of the snapshot.
func (s *Snapshot) New() (*Runtime, error) {
	r, err := s.newRuntime(s.option, s.registryID)
	if err != nil {
		return nil, fmt.Errorf("failed to create QJS runtime: %w", err)
	}

	r.snapshot = s

	return r, nil
}

// Recycle closes the runtime and returns a new one with the state of the snapshot. It
// is faster than New, because it uses the memory of the closed runtime when possible.
// Values of the closed runtime can not be used any more.
func (s *Snapshot) Recycle(r *Runtime) (*Runtime, error) {
	inst := s.takeInstance(r)
	if inst == nil {
		r.Close()

		return s.New()
	}

	next := newRuntime(s.option, s.registryID)
	next.instance = inst
	next.snapshot = s
	inst.runtime.Store(next)

	next, err := s.start(next, s.size)
	if err != nil {
		return nil, fmt.Errorf("failed to create QJS runtime: %w", err)
	}

	return next, nil
}

// NewPool creates a pool of runtimes with the state of the snapshot. Unlike the pool of
// the function NewPool, it recycles a runtime after each use, so that scripts never see
// what earlier ones have changed. The setup functions run each time that Get returns a
// runtime, for example to set Go functions that need values of the current request.
func (s *Snapshot) NewPool(size int, setupFuncs ...func(*Runtime) error) *Pool {
	pool := NewPool(size, s.option, setupFuncs...)
	pool.snapshot = s

	return pool
}

func (s *Snapshot) copyMemory(memory []byte) {
	for offset := int(s.offset); offset < len(memory); {
		end := offset
		for end < len(memory) && !bytes.Equal(memory[end:end+snapshotPage], zeroPage[:]) {
			end += snapshotPage
		}

		if end > offset {
			s.parts = append(s.parts, memoryPart{uint32(offset), bytes.Clone(memory[offset:end])})
		}

		offset = end + snapshotPage
	}
}

func (s *Snapshot) newRuntime(option Option, registryID uint64) (*Runtime, error) {
	r := newRuntime(option, registryID)

	if err := s.host.instantiate(r, s.size); err != nil {
		return nil, err
	}

	memory := r.instance.module.Memory()
	used := memory.Size()

	if used < s.size {
		if _, ok := memory.Grow((s.size - used) / wasmPageSize); !ok {
			r.instance.close()

			return nil, errNotInitialized
		}
	}

	return s.start(r, used)
}

// takeInstance closes the runtime without its instance. It returns nil if the instance
// can not be used again, and does not close the runtime then.
func (s *Snapshot) takeInstance(r *Runtime) (inst *instance) {
	if r == nil {
		return nil
	}

	var err error

	defer func() {
		if err != nil {
			inst = nil
		}
	}()
	defer recoverFailure(nil, &err)

	r.gate.enter()
	defer r.gate.leave()

	if r.gate.depth != 1 || r.failure.Load() != nil || r.snapshot != s || r.mem.mem.Size() != s.size {
		return nil
	}

	if r.exec("QJS_EndCopy") == 0 {
		return nil
	}

	r.failure.CompareAndSwap(nil, &errClosedRuntime)

	inst = r.instance
	inst.functions = r.functions
	// Go code can still have a reference to the memory.
	r.mem.mem = closedMemory{}
	r.release()

	return inst
}

// start gives the instance of the runtime the state of the snapshot. Only the first used
// bytes of the memory can have another content than zeros.
func (s *Snapshot) start(r *Runtime, used uint32) (_ *Runtime, err error) {
	defer r.closeAfterFailure(&err)

	r.useInstance()

	memory, ok := r.mem.mem.Read(0, s.size)
	if !ok {
		return nil, errNotInitialized
	}

	s.restore(memory, used)

	for id, value := range s.proxies {
		r.registry.proxies[id] = value
	}

	r.registry.proxies[r.context.registryID] = r.context

	readEnvironment := uint64(0)
	if r.option.ModuleConfig != nil {
		readEnvironment = 1
	}

	if r.call(
		"QJS_StartCopy",
		s.handle,
		uint64(r.option.MemoryLimit),
		uint64(r.option.MaxStackSize),
		uint64(r.option.MaxExecutionTime),
		uint64(r.option.GCThreshold),
		readEnvironment,
	) != 0 {
		return nil, errNotInitialized
	}

	r.setState(s.handle, s.context, s.global)

	return r, nil
}

// restore writes the state to the memory. Most pages have not changed when a runtime is
// recycled. These are only read, because the speed of writing to memory limits how many
// goroutines can recycle runtimes at the same time.
func (s *Snapshot) restore(memory []byte, used uint32) {
	offset := s.offset

	for _, part := range s.parts {
		clearPages(memory, offset, min(part.offset, used))

		offset = part.offset

		for data := part.data; len(data) > 0; data = data[snapshotPage:] {
			page := memory[offset : offset+snapshotPage]
			if !bytes.Equal(page, data[:snapshotPage]) {
				copy(page, data)
			}

			offset += snapshotPage
		}
	}

	clearPages(memory, offset, used)
}

// clearPages fills the memory from start to end with zeros.
func clearPages(memory []byte, start, end uint32) {
	for ; start < end; start += snapshotPage {
		page := memory[start : start+snapshotPage]
		if !bytes.Equal(page, zeroPage[:]) {
			clear(page)
		}
	}
}

// baseSnapshot returns the snapshot of a new runtime for these options. It is nil if
// the runtime must be created without one.
func (h *host) baseSnapshot(option Option, private bool) *Snapshot {
	if private || option.StartFunctionName != "" {
		return nil
	}

	h.baseOnce.Do(func() {
		if h.compiled.ExportedFunctions()["QJS_PrepareSnapshot"] == nil {
			return
		}

		// The other options are set in the copies.
		option, err := getRuntimeOption(Option{CloseOnContextDone: option.CloseOnContextDone})
		if err != nil {
			return
		}

		r, err := h.newRuntime(option)
		if err != nil {
			return
		}
		defer r.Close()

		h.base, _ = r.snapshotWith(0)
	})

	return h.base
}

// closedMemory is the memory of a runtime whose instance is used by another one.
type closedMemory struct{ api.Memory }

func (closedMemory) Size() uint32                       { return 0 }
func (closedMemory) Read(uint32, uint32) ([]byte, bool) { return nil, false }
func (closedMemory) ReadUint32Le(uint32) (uint32, bool) { return 0, false }
func (closedMemory) ReadUint64Le(uint32) (uint64, bool) { return 0, false }
func (closedMemory) Write(uint32, []byte) bool          { return false }
func (closedMemory) WriteUint32Le(uint32, uint32) bool  { return false }
func (closedMemory) WriteUint64Le(uint32, uint64) bool  { return false }
