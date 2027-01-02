package qjs

import (
	"errors"
	"fmt"
	"sync"
	"sync/atomic"
)

// Runtime wraps a QuickJS runtime with memory management.
type Runtime struct {
	instance *instance
	mem      *Mem
	option   Option
	handle   *Handle
	context  *Context
	registry *ProxyRegistry

	// deadlinePtr is the address of the execution deadline in the memory of the runtime.
	// It is 0 when there is no execution time limit.
	deadlinePtr uint32
	// gate controls which goroutine can use the instance.
	gate *gate
	// calls has memory for the values that Go functions get.
	calls goCalls
	// history identifies what the runtime has done so far.
	history history
	// unreachable holds the values that the garbage collector found.
	unreachable unreachableValues
	// collectedSize is the size of the memory at the last garbage collection
	// that collectArguments has started.
	collectedSize uint32
	// failure is the error that made the runtime unusable.
	failure atomic.Pointer[error]
}

// newRuntime creates a runtime that has no instance yet.
func newRuntime(option Option) *Runtime {
	registry := NewProxyRegistry()
	r := &Runtime{
		option:   option,
		context:  &Context{Context: option.Context},
		registry: registry,
		gate:     newGate(),
	}
	r.context.runtime = r
	registry.context = r.context
	r.context.registryID = registry.Register(r.context)

	return r
}

// New creates a QuickJS runtime with optional configuration.
func New(options ...Option) (r *Runtime, err error) {
	option, err := getRuntimeOption(options...)
	if err != nil {
		return nil, fmt.Errorf("failed to get runtime options: %w", err)
	}

	if r, err = createRuntime(option); err != nil {
		return nil, fmt.Errorf("failed to create QJS runtime: %w", err)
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

// createRuntime creates a runtime without a module loader.
func createRuntime(option Option) (_ *Runtime, err error) {
	r := newRuntime(option)
	// The calls that create a runtime are always the same.
	r.history.stopped.Store(true)

	if r.instance, err = newInstance(r); err != nil {
		return nil, err
	}

	defer r.closeAfterFailure(&err)

	r.useInstance()

	if current := templates.ready.Load(); current != nil {
		current.copyTo(r.instance)
		r.setState(current.state)
	} else {
		state := r.createState()
		r.setState(state)
		templates.learn(r.instance, state)
	}

	started := r.call(
		"QJS_Start",
		r.handle.raw,
		uint64(option.MemoryLimit),
		uint64(option.MaxStackSize),
		uint64(option.MaxExecutionTime),
		uint64(option.GCThreshold),
	)
	if started == 0 {
		return nil, errNotInitialized
	}

	r.history.start(&option)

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

// IsUsable returns false when the runtime is closed or when a call into QuickJS was
// aborted, for example because its context was done. The state of QuickJS is unknown
// after that, so such a runtime can only be closed.
func (r *Runtime) IsUsable() bool {
	return r != nil && r.failure.Load() == nil
}

// Mem returns the memory of this runtime.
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
			r.exec("QJS_Flush")
			r.failure.CompareAndSwap(nil, &errClosedRuntime)
		}()
	}

	if r.instance != nil {
		// Go code can still have a reference to the memory.
		r.mem.mem = &memory{}
		r.instance.close()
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

// Call invokes a C function by name with the given arguments.
func (r *Runtime) Call(name string, args ...uint64) *Handle {
	return NewHandle(r, r.call(name, args...))
}

// CallUnPack calls a C function, unpacks the returned pointer and
// releases it. It must not be used when the pointer also owns the data.
func (r *Runtime) CallUnPack(name string, args ...uint64) (uint32, uint32) {
	result := r.Call(name, args...)
	defer result.Free()

	return r.mem.UnpackPtr(result.raw)
}

// Malloc allocates memory in the memory of the runtime and returns a pointer to it.
func (r *Runtime) Malloc(size uint64) uint64 {
	r.begin()
	defer r.end()

	return r.mallocHeld(size)
}

// FreeHandle releases memory allocated in the memory of the runtime.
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

	r.run(r.instance.image.freeValue, r.context.Raw(), val)
}

// NewBytesHandle creates a handle for byte data in memory.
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
	r.mem = &Mem{mem: r.instance.memory, gate: r.gate}
}

// runtimeState has the values of QuickJS that Go keeps. They are the same in each copy of a runtime.
type runtimeState struct {
	runtime, context, global uint64
	deadlinePtr              uint32
}

// createState creates the QuickJS runtime.
func (r *Runtime) createState() runtimeState {
	handle := r.call("New_QJS")
	if handle == 0 {
		panic(errNotInitialized)
	}

	context := r.call("QJS_GetContext", handle)

	return runtimeState{
		runtime:     handle,
		context:     context,
		global:      r.call("JS_GetGlobalObject", context),
		deadlinePtr: uint32(r.call("QJS_ExecDeadline")),
	}
}

func (r *Runtime) setState(state runtimeState) {
	r.handle = NewHandle(r, state.runtime)
	r.context.handle = NewHandle(r, state.context)
	r.context.global = r.context.NewValue(NewHandle(r, state.global))

	if r.option.MaxExecutionTime > 0 {
		r.deadlinePtr = state.deadlinePtr
	}
}

// release drops the references to the instance and to Go values.
func (r *Runtime) release() {
	r.registry.Clear()
	r.unreachable.take()

	r.context = nil
	r.instance = nil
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

// recoverFailure turns the panic of a failed call into an error.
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
		return rt, nil
	// Pool is empty, need to create new runtime
	default:
	}

	// Double-check with lock to avoid race conditions
	p.mu.Lock()
	defer p.mu.Unlock()

	select {
	case rt := <-p.pools:
		return rt, nil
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

	select {
	case p.pools <- rt:
		// Successfully returned to pool
	default:
		// Pool is full, close the runtime
		rt.Close()
	}
}

// createNewRuntime creates a new runtime with setup functions applied.
func (p *Pool) createNewRuntime() (*Runtime, error) {
	rt, err := New(p.option)
	if err != nil {
		return nil, fmt.Errorf("failed to create new runtime: %w", err)
	}

	for i, setupFunc := range p.setupFuncs {
		err := setupFunc(rt)
		if err != nil {
			rt.Close()

			return nil, fmt.Errorf("setup function %d failed: %w", i, err)
		}
	}

	return rt, nil
}
