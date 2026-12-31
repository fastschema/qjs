package qjs

import (
	"context"
	"fmt"
	"sync"
	"sync/atomic"

	"github.com/tetratelabs/wazero"
	"github.com/tetratelabs/wazero/api"
	"github.com/tetratelabs/wazero/experimental"
	wsp1 "github.com/tetratelabs/wazero/imports/wasi_snapshot_preview1"
)

// Runtimes with the same key share a host. The hosts live as long as the process.
var (
	hostsMutex sync.Mutex
	hosts      = map[hostKey]*host{}
	caches     = map[string]wazero.CompilationCache{}
)

// hostKey identifies a shared host.
type hostKey struct {
	cacheDir           string
	bytesHash          uint64
	closeOnContextDone bool
}

// host is a wazero runtime with the compiled QuickJS module and the Go functions that
// the module imports. It can have any number of instances of the module.
type host struct {
	wrt      wazero.Runtime
	compiled wazero.CompiledModule
	// cache is only set when it is not shared.
	cache wazero.CompilationCache
	// instances holds the *instance for each api.Module.
	instances sync.Map

	// base is a snapshot of a new runtime, or nil if there is none.
	base     *Snapshot
	baseOnce sync.Once
}

// instance is an instance of the QuickJS module. When it is used again, another
// runtime owns it.
type instance struct {
	host    *host
	module  api.Module
	runtime atomic.Pointer[Runtime]

	// The functions of the last runtime. wazero allocates a stack for each of them, so
	// the next runtime uses them again.
	malloc    api.Function
	free      api.Function
	functions []map[string]api.Function
}

var embeddedHash = sync.OnceValue(func() uint64 { return hashBytes(wasmBytes) })

// hostFor returns the host for a runtime with these options.
func hostFor(option Option) (h *host, private bool, err error) {
	// The proxy function can not be shared.
	if option.DisableBuildCache || option.ProxyFunction != nil {
		h, err = newPrivateHost(option)

		return h, true, err
	}

	key := hostKey{
		cacheDir:           option.CacheDir,
		closeOnContextDone: option.CloseOnContextDone,
	}
	if len(option.QuickJSWasmBytes) > 0 {
		key.bytesHash = hashBytes(option.QuickJSWasmBytes)
	} else {
		key.bytesHash = embeddedHash()
	}

	// Runtimes that start at the same time must not all compile the module.
	hostsMutex.Lock()
	defer hostsMutex.Unlock()

	if h, ok := hosts[key]; ok {
		return h, false, nil
	}

	cache, err := sharedCache(key.cacheDir)
	if err != nil {
		return nil, false, err
	}

	if h, err = newHost(option, cache); err != nil {
		return nil, false, err
	}

	hosts[key] = h

	return h, false, nil
}

// sharedCache returns the cache with the machine code. hostsMutex must be locked.
func sharedCache(cacheDir string) (wazero.CompilationCache, error) {
	if cache, ok := caches[cacheDir]; ok {
		return cache, nil
	}

	cache, err := newCompilationCache(cacheDir)
	if err != nil {
		return nil, err
	}

	caches[cacheDir] = cache

	return cache, nil
}

func newCompilationCache(cacheDir string) (wazero.CompilationCache, error) {
	if cacheDir == "" {
		return wazero.NewCompilationCache(), nil
	}

	cache, err := wazero.NewCompilationCacheWithDir(cacheDir)
	if err != nil {
		return nil, fmt.Errorf("failed to create compilation cache with dir %s: %w", cacheDir, err)
	}

	return cache, nil
}

// newPrivateHost creates a host for a single runtime.
func newPrivateHost(option Option) (*host, error) {
	if !option.DisableBuildCache {
		hostsMutex.Lock()
		defer hostsMutex.Unlock()

		cache, err := sharedCache(option.CacheDir)
		if err != nil {
			return nil, err
		}

		return newHost(option, cache)
	}

	cache, err := newCompilationCache(option.CacheDir)
	if err != nil {
		return nil, err
	}

	h, err := newHost(option, cache)
	if err != nil {
		_ = cache.Close(context.Background())

		return nil, err
	}

	h.cache = cache

	return h, nil
}

func newHost(option Option, cache wazero.CompilationCache) (_ *host, err error) {
	// A shared host is used after the context of the first runtime is done.
	ctx := context.WithoutCancel(option.Context)
	h := &host{
		wrt: wazero.NewRuntimeWithConfig(ctx, wazero.
			NewRuntimeConfig().
			WithCompilationCache(cache).
			WithCloseOnContextDone(option.CloseOnContextDone)),
	}

	defer func() {
		if err != nil {
			_ = h.wrt.Close(ctx)
		}
	}()

	qjsBytes := wasmBytes
	if len(option.QuickJSWasmBytes) > 0 {
		qjsBytes = option.QuickJSWasmBytes
	}

	if h.compiled, err = h.wrt.CompileModule(ctx, qjsBytes); err != nil {
		return nil, fmt.Errorf("failed to create global compiled module: failed to compile qjs module: %w", err)
	}

	if _, err = wsp1.Instantiate(ctx, h.wrt); err != nil {
		return nil, fmt.Errorf("failed to instantiate WASI: %w", err)
	}

	builder := h.wrt.NewHostModuleBuilder("env")
	if option.ProxyFunction != nil {
		builder.NewFunctionBuilder().WithFunc(option.ProxyFunction).Export("jsFunctionProxy")
	} else {
		h.export(builder, "jsFunctionProxy", func(r *Runtime, stack []uint64) {
			// The context of QuickJS is not needed.
			stack[0] = r.callGoFunction(stack[1], uint32(stack[2]), uint32(stack[3]))
		}, []api.ValueType{api.ValueTypeI32, api.ValueTypeI64, api.ValueTypeI32, api.ValueTypeI32}, api.ValueTypeI64)
	}

	h.export(builder, "jsWait", func(r *Runtime, stack []uint64) {
		r.hostWait(uint32(stack[0]))
	}, []api.ValueType{api.ValueTypeI32})
	h.export(builder, "jsReleaseGoValue", func(r *Runtime, stack []uint64) {
		r.registry.Unregister(stack[0])
	}, []api.ValueType{api.ValueTypeI64})

	if _, err = builder.Instantiate(ctx); err != nil {
		return nil, fmt.Errorf("failed to setup host module: %w", err)
	}

	return h, nil
}

// runtimeOf returns the runtime of the module that calls a Go function.
func (h *host) runtimeOf(module api.Module) *Runtime {
	value, _ := h.instances.Load(module)
	inst, _ := value.(*instance)

	return inst.runtime.Load()
}

// export adds a function that the module can call. The stack holds the parameters, and
// then the result. Unlike WithFunc of wazero, this does not need reflection, which would
// take most of the time of a call.
func (h *host) export(
	builder wazero.HostModuleBuilder,
	name string,
	fn func(r *Runtime, stack []uint64),
	params []api.ValueType,
	results ...api.ValueType,
) {
	builder.NewFunctionBuilder().WithGoModuleFunction(
		api.GoModuleFunc(func(_ context.Context, module api.Module, stack []uint64) {
			fn(h.runtimeOf(module), stack)
		}),
		params,
		results,
	).Export(name)
}

// linearMemory is the memory of an instance. It is allocated with the size that the
// instance needs, because growing the memory copies it.
type linearMemory struct{ data []byte }

func (m *linearMemory) Reallocate(size uint64) []byte {
	if size > uint64(cap(m.data)) {
		m.data = append(m.data, make([]byte, size-uint64(len(m.data)))...)
	}

	m.data = m.data[:size]

	return m.data
}

func (m *linearMemory) Free() { m.data = nil }

// instantiate creates an instance of the module for the runtime. The memory of the
// instance can grow to memorySize without a copy.
func (h *host) instantiate(r *Runtime, memorySize uint32) (err error) {
	// The functions of the options can panic.
	defer func() {
		if failure := AnyToError(recover()); failure != nil {
			err = failure
		}
	}()

	inst := &instance{host: h}
	inst.runtime.Store(r)

	config, err := r.option.moduleConfig(func(ns int64) { inst.runtime.Load().gate.sleep(ns) })
	if err != nil {
		return err
	}

	// The start function can sleep.
	r.gate.enter()
	defer r.gate.leave()

	ctx := experimental.WithMemoryAllocator(r.option.Context, experimental.MemoryAllocatorFunc(
		func(capacity, _ uint64) experimental.LinearMemory {
			return &linearMemory{make([]byte, 0, max(capacity, uint64(memorySize)))}
		},
	))

	// Instances have no name, because names must be unique.
	inst.module, err = h.wrt.InstantiateModule(ctx, h.compiled, config.WithName(""))
	if err != nil {
		return fmt.Errorf("failed to instantiate module: %w", err)
	}

	h.instances.Store(inst.module, inst)
	r.instance = inst

	return nil
}

func (inst *instance) close() {
	inst.host.instances.Delete(inst.module)
	_ = inst.module.Close(context.Background())
}

func (h *host) close() {
	ctx := context.Background()
	_ = h.wrt.Close(ctx)

	if h.cache != nil {
		_ = h.cache.Close(ctx)
	}
}
