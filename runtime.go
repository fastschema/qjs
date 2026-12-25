package qjs

import (
	"context"
	_ "embed"
	"errors"
	"fmt"
	"sync"
	"sync/atomic"

	"github.com/tetratelabs/wazero"
	"github.com/tetratelabs/wazero/api"
	wsp1 "github.com/tetratelabs/wazero/imports/wasi_snapshot_preview1"
)

//go:embed qjs.wasm
var wasmBytes []byte

// The compiled QuickJS modules and their machine code are shared by all runtimes
// with the same key. They live as long as the process.
var (
	compilationMutex  sync.Mutex
	compilationCaches = map[string]wazero.CompilationCache{}
	compiledModules   = map[compiledModuleKey]wazero.CompiledModule{}

	// compilePerRuntime is set when wazero can not instantiate a shared module.
	compilePerRuntime atomic.Bool
)

// compiledModuleKey identifies a shared module.
type compiledModuleKey struct {
	cacheDir           string
	bytesHash          uint64
	closeOnContextDone bool
}

// Runtime wraps a QuickJS WebAssembly runtime with memory management.
type Runtime struct {
	wrt      wazero.Runtime
	module   api.Module
	malloc   api.Function
	free     api.Function
	mem      *Mem
	option   Option
	handle   *Handle
	context  *Context
	registry *ProxyRegistry

	// cache is only set when the runtime does not use a shared cache.
	cache wazero.CompilationCache

	// deadlinePtr is the address of the execution deadline in WASM memory.
	// It is 0 when there is no execution time limit.
	deadlinePtr uint32
	// callDepth is the number of calls into the WASM module that are running.
	callDepth atomic.Int32
	// failure is the error that made the runtime unusable.
	failure atomic.Pointer[error]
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

func newRuntimeConfig(option Option, cache wazero.CompilationCache) wazero.RuntimeConfig {
	return wazero.
		NewRuntimeConfig().
		WithCompilationCache(cache).
		WithCloseOnContextDone(option.CloseOnContextDone)
}

func compileModule(ctx context.Context, wrt wazero.Runtime, qjsBytes []byte) (wazero.CompiledModule, error) {
	compiled, err := wrt.CompileModule(ctx, qjsBytes)
	if err != nil {
		return nil, fmt.Errorf("failed to compile qjs module: %w", err)
	}

	return compiled, nil
}

// sharedModule returns the compiled QuickJS module and the cache with its machine
// code. The module is compiled when it is needed for the first time.
func sharedModule(option Option, qjsBytes []byte) (wazero.CompiledModule, wazero.CompilationCache, error) {
	key := compiledModuleKey{
		cacheDir:           option.CacheDir,
		bytesHash:          hashBytes(qjsBytes),
		closeOnContextDone: option.CloseOnContextDone,
	}

	// Runtimes that start at the same time must not all compile the module.
	compilationMutex.Lock()
	defer compilationMutex.Unlock()

	cache, ok := compilationCaches[key.cacheDir]
	if !ok {
		var err error
		if cache, err = newCompilationCache(key.cacheDir); err != nil {
			return nil, nil, err
		}

		compilationCaches[key.cacheDir] = cache
	}

	if compiled, ok := compiledModules[key]; ok {
		return compiled, cache, nil
	}

	// This runtime owns the shared module, so it is not closed.
	wrt := wazero.NewRuntimeWithConfig(option.Context, newRuntimeConfig(option, cache))

	compiled, err := compileModule(option.Context, wrt, qjsBytes)
	if err != nil {
		return nil, nil, err
	}

	compiledModules[key] = compiled

	return compiled, cache, nil
}

// New creates a QuickJS runtime with optional configuration.
func New(options ...Option) (_ *Runtime, err error) {
	var runtime *Runtime

	defer func() {
		if rerr := AnyToError(recover()); rerr != nil {
			err = fmt.Errorf("failed to create QJS runtime: %w", rerr)
		}

		if err != nil && runtime != nil {
			runtime.closeWazero()
		}
	}()

	proxyRegistry := NewProxyRegistry()

	option, err := getRuntimeOption(proxyRegistry, options...)
	if err != nil {
		return nil, fmt.Errorf("failed to get runtime options: %w", err)
	}

	runtime = &Runtime{
		option:   option,
		context:  &Context{Context: option.Context},
		registry: proxyRegistry,
	}
	proxyRegistry.context = runtime.context

	qjsBytes := wasmBytes
	if len(option.QuickJSWasmBytes) > 0 {
		qjsBytes = option.QuickJSWasmBytes
	}

	var (
		compiled wazero.CompiledModule
		cache    wazero.CompilationCache
	)

	if option.DisableBuildCache {
		cache, err = newCompilationCache(option.CacheDir)
		runtime.cache = cache
	} else {
		compiled, cache, err = sharedModule(option, qjsBytes)
	}

	if err != nil {
		return nil, fmt.Errorf("failed to create global compiled module: %w", err)
	}

	runtime.wrt = wazero.NewRuntimeWithConfig(option.Context, newRuntimeConfig(option, cache))

	if _, err := wsp1.Instantiate(option.Context, runtime.wrt); err != nil {
		return nil, fmt.Errorf("failed to instantiate WASI: %w", err)
	}

	if _, err := runtime.wrt.NewHostModuleBuilder("env").
		NewFunctionBuilder().
		WithFunc(option.ProxyFunction).
		Export("jsFunctionProxy").
		Instantiate(option.Context); err != nil {
		return nil, fmt.Errorf("failed to setup host module: %w", err)
	}

	if err := runtime.instantiate(compiled, qjsBytes); err != nil {
		return nil, err
	}

	runtime.initializeRuntime()

	return runtime, nil
}

func (r *Runtime) Raw() uint64 {
	return r.handle.raw
}

// FreeQJSRuntime frees the QJS runtime.
func (r *Runtime) FreeQJSRuntime() {
	defer func() {
		err := AnyToError(recover())
		if err != nil {
			panic(fmt.Errorf("failed to free QJS runtime: %w", err))
		}
	}()

	if r.handle == nil || r.handle.raw == 0 {
		panic(ErrRuntimeClosed)
	}

	raw := r.handle.raw
	r.handle.raw = 0
	r.Call("QJS_Free", raw)
}

// IsUsable returns false when the runtime is closed or when a call into the WASM
// module was aborted, for example because its context was done. The state of
// QuickJS is unknown after that, so such a runtime can only be closed.
func (r *Runtime) IsUsable() bool {
	return r != nil && r.handle != nil && r.handle.raw != 0 && r.failure.Load() == nil
}

// Mem returns the WebAssembly memory interface for this runtime.
func (r *Runtime) Mem() *Mem {
	return r.mem
}

// String returns a string representation of the runtime.
func (r *Runtime) String() string {
	return fmt.Sprintf("QJSRuntime: %p", r)
}

// Close cleanly shuts down the runtime and frees all associated resources.
func (r *Runtime) Close() {
	if r == nil {
		return
	}

	// Free QJS runtime handle. After a failed call the memory is in an unknown
	// state, so it is only released as a whole.
	if r.IsUsable() {
		r.FreeQJSRuntime()
	}

	r.handle = nil

	r.closeWazero()

	// Clear references
	if r.context != nil {
		r.context = nil
	}

	if r.registry != nil {
		r.registry.Clear()
		r.registry = nil
	}

	// Clear function references
	r.malloc = nil
	r.free = nil
	r.mem = nil
}

// Load executes a JavaScript file in the runtime's context.
func (r *Runtime) Load(file string, flags ...EvalOptionFunc) (*Value, error) {
	return r.context.Load(file, flags...)
}

// Eval executes JavaScript code in the runtime's context.
func (r *Runtime) Eval(file string, flags ...EvalOptionFunc) (*Value, error) {
	return r.context.Eval(file, flags...)
}

// Compile compiles JavaScript code to bytecode without executing it.
func (r *Runtime) Compile(file string, flags ...EvalOptionFunc) ([]byte, error) {
	return r.context.Compile(file, flags...)
}

// Context returns the JavaScript execution context for this runtime.
func (r *Runtime) Context() *Context {
	return r.context
}

// Call invokes a WebAssembly function by name with the given arguments.
func (r *Runtime) Call(name string, args ...uint64) *Handle {
	return NewHandle(r, r.call(name, args...))
}

// CallUnPack calls a WebAssembly function, unpacks the returned pointer and
// releases it. It must not be used when the pointer also owns the data.
func (r *Runtime) CallUnPack(name string, args ...uint64) (uint32, uint32) {
	result := r.Call(name, args...)
	defer result.Free()

	return r.mem.UnpackPtr(result.raw)
}

// Malloc allocates memory in the WebAssembly linear memory and return a pointer to it.
func (r *Runtime) Malloc(size uint64) uint64 {
	r.panicIfFailed()

	ptrs, err := r.malloc.Call(r.context, size)
	if err != nil {
		panic(r.fail("failed to allocate memory", err))
	}

	return ptrs[0]
}

// FreeHandle releases memory allocated in WebAssembly linear memory.
func (r *Runtime) FreeHandle(ptr uint64) {
	// The whole memory is released when a failed runtime is closed.
	if r.failure.Load() != nil {
		return
	}

	if _, err := r.free.Call(r.context, ptr); err != nil {
		panic(r.fail("failed to free memory", err))
	}
}

// FreeJsValue frees a JavaScript value in the QuickJS runtime.
func (r *Runtime) FreeJsValue(val uint64) {
	// The whole memory is released when a failed runtime is closed.
	if r.failure.Load() != nil {
		return
	}

	r.Call("QJS_FreeValue", r.context.Raw(), val)
}

// NewBytesHandle creates a handle for byte data in WebAssembly memory.
func (r *Runtime) NewBytesHandle(b []byte) *Handle {
	if len(b) == 0 {
		return nil
	}

	ptr := r.Malloc(uint64(len(b)))
	r.mem.MustWrite(uint32(ptr), b)

	return NewHandle(r, ptr)
}

// NewStringHandle creates a handle for string data with null termination.
func (r *Runtime) NewStringHandle(v string) *Handle {
	// Allocate len+1 for null terminator
	ptr := r.Malloc(uint64(len(v) + 1))

	// Write string data
	r.mem.MustWrite(uint32(ptr), []byte(v))
	// Add null terminator
	r.mem.MustWrite(uint32(ptr)+uint32(len(v)), []byte{0})

	return NewHandle(r, ptr)
}

// closeWazero closes the wazero runtime. It owns the QuickJS module and the host
// modules. wazero caches host modules under a pointer-derived ID, so they stay in
// the shared compilation cache until their runtime is closed.
func (r *Runtime) closeWazero() {
	ctx := context.WithoutCancel(r.option.Context)

	if r.wrt != nil {
		_ = r.wrt.Close(ctx)
		r.wrt = nil
		r.module = nil
	}

	if r.cache != nil {
		_ = r.cache.Close(ctx)
		r.cache = nil
	}
}

// instantiate creates the QuickJS module instance.
//
// A compiled module holds function type IDs of the wazero runtime that compiled
// it. wazero v1.12.0 compares them with the IDs of the instantiating runtime and
// rejects the shared module. The module is then compiled again, which is slower
// but still uses the cached machine code.
func (r *Runtime) instantiate(shared wazero.CompiledModule, qjsBytes []byte) (err error) {
	ctx, config := r.option.Context, r.option.moduleConfig()

	if shared != nil && !compilePerRuntime.Load() {
		if r.module, err = r.wrt.InstantiateModule(ctx, shared, config); err == nil {
			return nil
		}
	}

	compiled, err := compileModule(ctx, r.wrt, qjsBytes)
	if err != nil {
		return fmt.Errorf("failed to create global compiled module: %w", err)
	}

	if r.module, err = r.wrt.InstantiateModule(ctx, compiled, config); err != nil {
		return fmt.Errorf("failed to instantiate module: %w", err)
	}

	if shared != nil {
		compilePerRuntime.Store(true)
	}

	return nil
}

// initializeRuntime sets up the runtime components after module instantiation.
func (r *Runtime) initializeRuntime() {
	r.malloc = r.module.ExportedFunction("malloc")
	r.free = r.module.ExportedFunction("free")
	r.mem = &Mem{mem: r.module.Memory()}
	r.handle = r.Call(
		"New_QJS",
		uint64(r.option.MemoryLimit),
		uint64(r.option.MaxStackSize),
		uint64(r.option.MaxExecutionTime),
		uint64(r.option.GCThreshold),
	)

	r.context.handle = r.Call("QJS_GetContext", r.handle.raw)
	r.context.runtime = r

	if r.option.MaxExecutionTime > 0 {
		r.deadlinePtr = uint32(r.call("QJS_ExecDeadline"))
	}
}

// fail marks the runtime as unusable and returns the error for the failed call.
func (r *Runtime) fail(message string, cause error) error {
	err := fmt.Errorf("%w: %s: %w", ErrRuntimeUnusable, message, cause)
	if ctxErr := r.option.Context.Err(); ctxErr != nil {
		err = fmt.Errorf("%w (%w)", err, ctxErr)
	}

	r.failure.CompareAndSwap(nil, &err)

	return err
}

func (r *Runtime) panicIfFailed() {
	if failure := r.failure.Load(); failure != nil {
		panic(*failure)
	}
}

// recoverFailure turns the panic of a failed WASM call into an error.
// Other panics are passed on.
func recoverFailure(value **Value, err *error) {
	switch r := recover().(type) {
	case nil:
	case error:
		if !errors.Is(r, ErrRuntimeUnusable) {
			panic(r)
		}

		if value != nil {
			*value = nil
		}

		*err = r
	default:
		panic(r)
	}
}

func (r *Runtime) call(name string, args ...uint64) uint64 {
	fn := r.module.ExportedFunction(name)
	if fn == nil {
		panic(fmt.Errorf("WASM function %s not found", name))
	}

	r.panicIfFailed()

	// The execution time limit applies to the outermost call.
	if r.callDepth.Add(1) == 1 && r.deadlinePtr != 0 {
		r.mem.mem.WriteUint64Le(r.deadlinePtr, 0)
	}
	defer r.callDepth.Add(-1)

	results, err := fn.Call(r.context, args...)
	if err != nil {
		panic(r.fail("failed to call "+name, err))
	}

	if len(results) == 0 {
		return 0
	}

	return results[0]
}

// Pool manages a collection of reusable QuickJS runtimes.
type Pool struct {
	pools      chan *Runtime
	size       int
	option     Option
	setupFuncs []func(*Runtime) error
	mu         sync.Mutex
}

// NewPool creates a new runtime pool with the specified size and configuration.
func NewPool(size int, option Option, setupFuncs ...func(*Runtime) error) *Pool {
	if size <= 0 {
		panic("pool size must be greater than 0")
	}

	p := &Pool{
		pools:      make(chan *Runtime, size),
		size:       size,
		option:     option,
		setupFuncs: setupFuncs,
	}

	return p
}

// Get returns a runtime from the pool or creates a new one if the pool is empty.
// The caller must call Put() to return the runtime when finished.
func (p *Pool) Get() (*Runtime, error) {
	if p == nil {
		return nil, errors.New("pool is nil")
	}

	// Try to get from pool first
	select {
	case rt := <-p.pools:
		return p.prepareRuntimeForUse(rt), nil
	// Pool is empty, need to create new runtime
	default:
	}

	// Double-check with lock to avoid race conditions
	p.mu.Lock()
	defer p.mu.Unlock()

	select {
	case rt := <-p.pools:
		return p.prepareRuntimeForUse(rt), nil
	default:
		return p.createNewRuntime()
	}
}

// Put returns the runtime back to the pool for reuse.
// If the pool is full or the runtime is not usable anymore, the runtime is closed.
func (p *Pool) Put(rt *Runtime) {
	if rt == nil {
		return
	}

	if !rt.IsUsable() {
		rt.Close()

		return
	}

	// Update stack top before returning to pool
	rt.Call("QJS_UpdateStackTop", rt.handle.raw)

	select {
	case p.pools <- rt:
		// Successfully returned to pool
	default:
		// Pool is full, close the runtime
		rt.Close()
	}
}

// prepareRuntimeForUse prepares a pooled runtime for use.
func (p *Pool) prepareRuntimeForUse(rt *Runtime) *Runtime {
	if rt != nil && rt.handle != nil {
		rt.Call("QJS_UpdateStackTop", rt.handle.raw)
	}

	return rt
}

// createNewRuntime creates a new runtime with setup functions applied.
func (p *Pool) createNewRuntime() (*Runtime, error) {
	rt, err := New(p.option)
	if err != nil {
		return nil, fmt.Errorf("failed to create new runtime: %w", err)
	}

	// Apply setup functions
	for i, setupFunc := range p.setupFuncs {
		err := setupFunc(rt)
		if err != nil {
			rt.Close()

			return nil, fmt.Errorf("setup function %d failed: %w", i, err)
		}
	}

	return rt, nil
}
