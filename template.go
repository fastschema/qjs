//go:build ((linux || darwin || windows) && (amd64 || arm64)) || (linux && arm)

package qjs

import (
	"bytes"
	"runtime"
	"sync"
	"sync/atomic"
	"unsafe"
)

// template is the memory of a new QuickJS runtime. A copy of it is a new runtime, which is much
// faster than to create all built-in objects again.
//
// All pointers into the region must be changed in a copy. They are where the memory of two runtimes
// that were created in the same way differs by the distance of their regions. When there is any other
// difference, each runtime is created in full.
type template struct {
	state runtimeState
	// data is the memory from stateOffset on. The rest of the memory only has zeros.
	data []byte
	// base is the address of the region that the pointers in data are for.
	base uint64
	// pointers has the positions of the pointers in data, in multiples of pointerSize.
	pointers []uint32
}

// templates makes the template from the first two runtimes.
var templates templateMaker

type templateMaker struct {
	ready atomic.Pointer[template]

	mu     sync.Mutex
	first  *template
	failed bool
}

// learn is called with an instance that has just been created.
func (m *templateMaker) learn(inst *instance, state runtimeState) {
	m.mu.Lock()
	defer m.mu.Unlock()

	if m.failed || m.ready.Load() != nil {
		return
	}

	used, ok := inst.usedMemory()
	if !ok || len(inst.memory.data) != startSize {
		m.failed = true

		return
	}

	current := &template{state: state, data: bytes.Clone(used), base: inst.region.address()}

	switch {
	case m.first == nil:
		m.first = current
	case m.first.base == current.base:
		// Nothing can be seen with the same region.
	case current.findPointers(m.first):
		m.first = nil
		m.ready.Store(current)
	default:
		m.first, m.failed = nil, true
	}
}

// findPointers returns false if the other runtime differs in more than its address.
func (t *template) findPointers(other *template) bool {
	if t.state != other.state || len(t.data) != len(other.data) {
		return false
	}

	for i := 0; i < len(t.data); i += pointerSize {
		value, otherValue := readPointer(t.data[i:]), readPointer(other.data[i:])
		if value == otherValue {
			continue
		}

		if offset := value - t.base; offset >= maxRegion || offset != otherValue-other.base {
			return false
		}

		t.pointers = append(t.pointers, uint32(i/pointerSize))
	}

	return true
}

// copyTo makes the instance a copy. Its memory must only have zeros from stateOffset on.
func (t *template) copyTo(inst *instance) {
	memory := inst.memory.data[stateOffset:]
	copy(memory, t.data)

	values := unsafe.Slice((*pointer)(unsafe.Pointer(&memory[0])), len(t.data)/pointerSize)
	distance := pointer(inst.region.address() - t.base) //nolint:unconvert,nolintlint // A pointer can have 32 bits.

	for _, position := range t.pointers {
		values[position] += distance
	}
}

// usedMemory returns the memory from stateOffset on that has been used. The rest only has zeros.
func (inst *instance) usedMemory() ([]byte, bool) {
	// See malloc_state in csrc/state.h.
	clean := readPointer(inst.memory.data[stateOffset+2*pointerSize:])

	// The last block can use one word more.
	end := clean + wordSize - inst.region.address()
	if end < stateOffset || end > uint64(len(inst.memory.data)) {
		return nil, false
	}

	return inst.memory.data[stateOffset : (end+wordSize-1)&^(wordSize-1)], true
}

func (r *region) address() uint64 { return uint64(uintptr(unsafe.Pointer(&r.data[0]))) }

// regions holds the regions of closed runtimes. To get memory from the system and to give it back takes
// longer than to create a runtime with a template.
var regions sync.Pool

type pooledRegion struct {
	region region
	// start is where the memory that can be used starts.
	start int
}

// maxPooledHeap and maxPooledCode limit the memory of a region in the pool after startSize and for machine
// code.
const (
	maxPooledHeap = 4 << 20
	maxPooledCode = 2 << 20
)

// takeRegion returns a region of a closed runtime with the same size and stack, if there is one. Its
// memory only has zeros from stackEnd on, except for the machine code.
func takeRegion(start, size int) (region, bool) {
	pooled, ok := regions.Get().(*pooledRegion)
	if !ok {
		return region{}, false
	}

	runtime.SetFinalizer(pooled, nil)

	if pooled.start != start || len(pooled.region.data) != size {
		pooled.region.release()

		return region{}, false
	}

	return pooled.region, true
}

// releaseRegion keeps the region for another runtime, or gives it back to the system.
func (inst *instance) releaseRegion() {
	// The finalizer releases what the pool drops. Only small instances are kept. Those of
	// the first runtimes must have different addresses, see learn.
	used, ok := inst.usedMemory()
	isLarge := len(inst.memory.data) > startSize+maxPooledHeap || inst.codeSize > maxPooledCode

	if !ok || isLarge || templates.ready.Load() == nil || inst.memory.exposed || inst.dropRegion {
		inst.region.release()

		return
	}

	clear(used)
	clear(inst.memory.data[stackEnd:stateOffset])

	pooled := &pooledRegion{region: inst.region, start: int(inst.memory.start)}
	runtime.SetFinalizer(pooled, func(pooled *pooledRegion) { pooled.region.release() })
	regions.Put(pooled)
}
