package qjs

import (
	_ "embed"
	"errors"
	"fmt"
	"sync"
	"sync/atomic"

	"github.com/tetratelabs/wazero/api"
)

//go:embed qjs.wasm
var wasmBytes []byte

// Runtime wraps a QuickJS WebAssembly runtime with memory management.
type Runtime struct {
	instance *instance
	malloc   api.Function
	free     api.Function
	mem      *Mem
	option   Option
	handle   *Handle
	context  *Context
	registry *ProxyRegistry

	// host is only set when no other runtime uses it.
	host *host
	// snapshot is set when the runtime was created from it.
	snapshot *Snapshot
	// proxy calls the Go functions of the runtime.
	proxy JsFunctionProxy

	// deadlinePtr is the address of the execution deadline in WASM memory.
	// It is 0 when there is no execution time limit.
	deadlinePtr uint32
	// gate controls which goroutine can use the WASM instance.
	gate *gate
	// functions holds the WASM functions for each level of nested calls. A function
	// must not be called again while it runs.
	functions []map[string]api.Function
	// unreachable holds the values that the garbage collector found.
	unreachable unreachableValues
	// collectedSize is the size of the WASM memory at the last garbage collection
	// that collectArguments has started.
	collectedSize uint32
	// failure is the error that made the runtime unusable.
	failure atomic.Pointer[error]
}

// newRuntime creates a runtime that has no instance yet. If registryID is 0, the
// context gets a new ID.
func newRuntime(option Option, registryID uint64) *Runtime {
	registry := NewProxyRegistry()
	r := &Runtime{
		option:   option,
		context:  &Context{Context: option.Context},
		registry: registry,
		gate:     newGate(),
		proxy:    createFuncProxyWithRegistry(registry),
	}
	r.context.runtime = r
	registry.context = r.context

	if registryID == 0 {
		registryID = registry.Register(r.context)
	}

	r.context.registryID = registryID

	return r
}

// New creates a QuickJS runtime with optional configuration.
func New(options ...Option) (r *Runtime, err error) {
	option, err := getRuntimeOption(options...)
	if err != nil {
		return nil, fmt.Errorf("failed to get runtime options: %w", err)
	}

	h, private, err := hostFor(option)
	if err != nil {
		return nil, fmt.Errorf("failed to create QJS runtime: %w", err)
	}

	if base := h.baseSnapshot(option, private); base != nil {
		r, err = base.newRuntime(option, 0)
	} else {
		r, err = h.newRuntime(option)
	}

	if err != nil {
		if private {
			h.close()
		}

		return nil, fmt.Errorf("failed to create QJS runtime: %w", err)
	}

	if private {
		r.host = h
	}

	if option.ModuleLoader == nil {
		return r, nil
	}

	// There can be too little memory for the module loader.
	defer func() {
		if failure := AnyToError(recover()); failure != nil {
			r.Close()

			r, err = nil, fmt.Errorf("failed to create QJS runtime: %w", failure)
		}
	}()

	r.context.setModuleLoader(option.ModuleLoader)

	return r, nil
}

// newRuntime creates a runtime without a snapshot.
func (h *host) newRuntime(option Option) (_ *Runtime, err error) {
	r := newRuntime(option, 0)
	if err := h.instantiate(r, 0); err != nil {
		return nil, err
	}

	defer r.closeAfterFailure(&err)

	r.useInstance()
	r.setState(
		r.call(
			"New_QJS",
			uint64(option.MemoryLimit),
			uint64(option.MaxStackSize),
			uint64(option.MaxExecutionTime),
			uint64(option.GCThreshold),
		),
		0,
		0,
	)

	return r, nil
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

	r.begin()
	defer r.gate.leave()

	r.freeHeld()
}

// IsUsable returns false when the runtime is closed or when a call into the WASM
// module was aborted, for example because its context was done. The state of
// QuickJS is unknown after that, so such a runtime can only be closed.
func (r *Runtime) IsUsable() bool {
	return r != nil && r.failure.Load() == nil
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
// It waits until other goroutines have finished their calls.
func (r *Runtime) Close() {
	if r == nil {
		return
	}

	r.gate.enter()
	defer r.gate.leave()

	// After a failed call the memory is in an unknown state, so it is only released
	// as a whole.
	if r.failure.Load() == nil {
		func() {
			// The runtime is closed anyway.
			defer func() { _ = recover() }()

			// Freeing each value takes time and is not needed, because the memory is
			// released as a whole. Only the output of scripts must be written.
			if r.instance.module.ExportedFunction("QJS_EndCopy") != nil {
				r.exec("QJS_EndCopy")
				r.failure.CompareAndSwap(nil, &errClosedRuntime)

				return
			}

			r.freeHeld()
		}()
	}

	if r.instance != nil {
		r.instance.close()
	}

	if r.host != nil {
		r.host.close()
	}

	r.release()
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
	r.begin()
	defer r.end()

	return r.mallocHeld(size)
}

// FreeHandle releases memory allocated in WebAssembly linear memory.
func (r *Runtime) FreeHandle(ptr uint64) {
	// The whole memory is released when a failed runtime is closed.
	if r.failure.Load() != nil {
		return
	}

	if !r.tryBegin() {
		return
	}
	defer r.end()

	r.freeMemoryHeld(ptr)
}

// FreeJsValue frees a JavaScript value in the QuickJS runtime.
func (r *Runtime) FreeJsValue(val uint64) {
	// The whole memory is released when a failed runtime is closed.
	if !isRefCounted(val) || r.failure.Load() != nil || !r.tryBegin() {
		return
	}
	defer r.end()

	r.exec("QJS_FreeValue", r.context.Raw(), val)
}

// NewBytesHandle creates a handle for byte data in WebAssembly memory.
func (r *Runtime) NewBytesHandle(b []byte) *Handle {
	if len(b) == 0 {
		return nil
	}

	r.begin()
	defer r.end()

	return NewHandle(r, r.copyHeld(string(b)))
}

// NewStringHandle creates a handle for string data with null termination.
func (r *Runtime) NewStringHandle(v string) *Handle {
	r.begin()
	defer r.end()

	return NewHandle(r, r.copyHeld(v))
}

// closeAfterFailure closes the instance of a runtime that could not be created. It must
// be deferred.
func (r *Runtime) closeAfterFailure(err *error) {
	if failure := AnyToError(recover()); failure != nil {
		*err = failure
	}

	if *err != nil {
		r.instance.close()
	}
}

// useInstance prepares calls of the functions of the instance.
func (r *Runtime) useInstance() {
	r.malloc = r.instance.module.ExportedFunction("malloc")
	r.free = r.instance.module.ExportedFunction("free")
	r.mem = &Mem{mem: r.instance.module.Memory(), gate: r.gate}
}

// setState sets the addresses of the QuickJS runtime and its context, and the global
// object. The last two are read from the runtime if they are 0.
func (r *Runtime) setState(handle, context, global uint64) {
	if handle == 0 {
		panic(errNotInitialized)
	}

	r.handle = NewHandle(r, handle)

	if context == 0 {
		context = r.call("QJS_GetContext", handle)
		global = r.call("JS_GetGlobalObject", context)
	}

	r.context.handle = NewHandle(r, context)
	r.context.global = r.context.NewValue(NewHandle(r, global))

	if r.option.MaxExecutionTime > 0 {
		r.deadlinePtr = uint32(r.call("QJS_ExecDeadline"))
	}
}

// release drops the references to the instance and to Go values.
func (r *Runtime) release() {
	r.registry.Clear()
	r.unreachable.take()

	r.context = nil
	r.instance = nil
	r.host = nil
	r.functions = nil
	r.malloc = nil
	r.free = nil
	r.mem = nil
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

// Pool manages a collection of reusable QuickJS runtimes.
type Pool struct {
	pools      chan *Runtime
	size       int
	option     Option
	setupFuncs []func(*Runtime) error
	mu         sync.Mutex
	// snapshot is not nil if the runtimes are recycled after each use.
	snapshot *Snapshot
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
		return p.prepareRuntimeForUse(rt)
	// Pool is empty, need to create new runtime
	default:
	}

	// Copies are created quickly, and can be created at the same time.
	if p.snapshot != nil {
		return p.createNewRuntime()
	}

	// Double-check with lock to avoid race conditions
	p.mu.Lock()
	defer p.mu.Unlock()

	select {
	case rt := <-p.pools:
		return p.prepareRuntimeForUse(rt)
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

	if !rt.IsUsable() || len(p.pools) == cap(p.pools) {
		rt.Close()

		return
	}

	if p.snapshot != nil {
		var err error
		if rt, err = p.snapshot.Recycle(rt); err != nil {
			return
		}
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
func (p *Pool) prepareRuntimeForUse(rt *Runtime) (*Runtime, error) {
	if rt.IsUsable() {
		rt.Call("QJS_UpdateStackTop", rt.handle.raw)
	}

	// A recycled runtime does not have the changes of the setup functions.
	if p.snapshot != nil {
		return p.setup(rt)
	}

	return rt, nil
}

// createNewRuntime creates a new runtime with setup functions applied.
func (p *Pool) createNewRuntime() (*Runtime, error) {
	var (
		rt  *Runtime
		err error
	)

	if p.snapshot != nil {
		rt, err = p.snapshot.New()
	} else {
		rt, err = New(p.option)
	}

	if err != nil {
		return nil, fmt.Errorf("failed to create new runtime: %w", err)
	}

	return p.setup(rt)
}

// setup applies the setup functions. It closes the runtime when one of them fails.
func (p *Pool) setup(rt *Runtime) (*Runtime, error) {
	for i, setupFunc := range p.setupFuncs {
		err := setupFunc(rt)
		if err != nil {
			rt.Close()

			return nil, fmt.Errorf("setup function %d failed: %w", i, err)
		}
	}

	return rt, nil
}
