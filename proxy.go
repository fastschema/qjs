package qjs

import (
	"context"
	cryptorand "crypto/rand"
	"encoding/binary"
	"fmt"
	"maps"
	"math/rand/v2"
	"runtime"
	"sync"

	"github.com/tetratelabs/wazero/api"
)

// ProxyRegistry stores Go functions that can be called from JavaScript.
// It provides thread-safe registration and retrieval of functions with automatic ID generation.
//
// Scripts can pass any ID to Go, so the IDs are random. A script can only use the
// IDs that it was given.
type ProxyRegistry struct {
	mu      sync.RWMutex
	ids     *rand.ChaCha8
	proxies map[uint64]any
	context *Context
}

// maxProxyID keeps IDs exact when they are stored in a JavaScript number.
const maxProxyID = 1<<53 - 1

// NewProxyRegistry creates a new thread-safe proxy registry.
func NewProxyRegistry() *ProxyRegistry {
	var seed [32]byte
	if _, err := cryptorand.Read(seed[:]); err != nil {
		panic(fmt.Errorf("failed to seed proxy registry: %w", err))
	}

	return &ProxyRegistry{
		ids:     rand.NewChaCha8(seed),
		proxies: make(map[uint64]any),
	}
}

// Register adds a function to the registry and returns its unique ID.
// This method is thread-safe and can be called concurrently.
func (r *ProxyRegistry) Register(fn any) uint64 {
	if fn == nil {
		return 0
	}

	r.mu.Lock()
	defer r.mu.Unlock()

	for {
		id := r.ids.Uint64() & maxProxyID
		if _, exists := r.proxies[id]; id != 0 && !exists {
			r.proxies[id] = fn

			return id
		}
	}
}

// Get retrieves a function by its ID.
// Returns the function and true if found, nil and false otherwise.
// This method is thread-safe and can be called concurrently.
func (r *ProxyRegistry) Get(id uint64) (any, bool) {
	if id == 0 {
		return nil, false
	}

	r.mu.RLock()
	fn, ok := r.proxies[id]
	r.mu.RUnlock()

	return fn, ok
}

// Unregister removes a function from the registry by its ID.
// Returns true if the function was found and removed, false otherwise.
// This method is thread-safe and can be called concurrently.
func (r *ProxyRegistry) Unregister(id uint64) bool {
	if id == 0 {
		return false
	}

	r.mu.Lock()

	_, exists := r.proxies[id]
	if exists {
		delete(r.proxies, id)
	}

	r.mu.Unlock()

	return exists
}

// Len returns the number of registered functions.
// This method is thread-safe.
func (r *ProxyRegistry) Len() int {
	r.mu.RLock()
	count := len(r.proxies)
	r.mu.RUnlock()

	return count
}

// Clear removes all registered functions from the registry.
// This method is thread-safe.
func (r *ProxyRegistry) Clear() {
	r.mu.Lock()
	r.proxies = make(map[uint64]any)
	r.mu.Unlock()
}

// copyProxies returns a copy of the entries for the registry of another runtime.
func (r *ProxyRegistry) copyProxies() map[uint64]any {
	r.mu.RLock()
	defer r.mu.RUnlock()

	return maps.Clone(r.proxies)
}

// JsFunctionProxy is the Go host function that will be imported by the WASM module.
// It corresponds to the following C declaration:
//
//	__attribute__((import_module("env"), import_name("jsFunctionProxy")))
//	extern JSValue jsFunctionProxy(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv);
//
// Parameters:
//   - ctx: 	JSContext pointer
//   - this: 	JSValueConst this (the "this" value)
//   - argc: 	int argc (number of arguments)
//   - argv: 	pointer to argv (an array of JSValueConst/JSValue, each 8 bytes - uint64)
type JsFunctionProxy = func(
	ctx context.Context,
	module api.Module,
	jsCtx uint32,
	thisVal uint64,
	argc uint32,
	argv uint32,
) (rs uint64)

// goFunction is the registry entry of a function that scripts can call.
type goFunction struct {
	call Function
	// value is the Go value that was converted to the function, if there is one.
	value any
}

// createFuncProxyWithRegistry creates a WASM function proxy that bridges JavaScript function calls to Go functions.
// It handles parameter extraction, error recovery, and result conversion between JS and Go.
func createFuncProxyWithRegistry(registry *ProxyRegistry) JsFunctionProxy {
	return func(
		_ context.Context,
		module api.Module,
		_ uint32,
		thisVal uint64,
		argc uint32,
		argv uint32,
	) uint64 {
		r := registry.context.runtime
		// Nested calls must not use the functions of the calls that wait for this one.
		depth := r.gate.depth
		level := depth + 1
		r.gate.level = level

		defer func() { r.gate.level = depth }()

		goFunc, this, err := getProxyFuncParams(registry, module.Memory(), thisVal, argc, argv)
		if err != nil {
			return r.throwHeld(err)
		}

		result, exception := r.runGoFunction(goFunc, this, depth, level)
		// The arguments are used until here.
		defer runtime.KeepAlive(this)

		// The runtime was closed or aborted in the meantime.
		if failure := r.failure.Load(); failure != nil {
			panic(*failure)
		}

		r.freeUnreachableHeld()
		r.collectArguments()

		if exception != nil {
			exception.handle.disown()

			return r.exec("JS_Throw", r.context.handle.raw, exception.Raw())
		}

		return r.returnHeld(this, result)
	}
}

// runGoFunction runs the Go function while other goroutines can use the runtime.
// It returns the result, or the value to throw.
func (r *Runtime) runGoFunction(goFunc Function, this *This, depth, level int) (result, exception *Value) {
	returned := false

	r.gate.release()

	defer func() {
		r.gate.resume(depth, level)

		// runtime.Goexit was called, so the script can not go on.
		if !returned {
			_ = r.fail("failed to run Go function", errGoexit)
		}
	}()

	func() {
		defer func() {
			if recovered := recover(); recovered != nil {
				result, exception = nil, handlePanicRecovery(this, recovered)
				returned = true
			}
		}()

		var err error
		if result, err = goFunc(this); err != nil {
			result, exception = nil, this.context.NewError(err)
		}

		returned = true
	}()

	return result, exception
}

// minCollectSize is the smallest size of the WASM memory that starts a garbage
// collection.
const minCollectSize = 16 << 20

// collectArguments starts a garbage collection when the WASM memory has doubled. Go
// does not know how much WASM memory the arguments use that it could free.
func (r *Runtime) collectArguments() {
	if size := r.mem.mem.Size(); size >= max(minCollectSize, 2*r.collectedSize) {
		r.collectedSize = size

		runtime.GC()
	}
}

func (r *Runtime) throwHeld(err error) uint64 {
	message := err.Error()
	ptr := r.copyHeld(message)

	defer r.freeMemoryHeld(ptr)

	return r.exec("QJS_ThrowInternalError", r.context.handle.raw, ptr)
}

// returnHeld passes the ownership of the result to the script.
func (r *Runtime) returnHeld(this *This, result *Value) uint64 {
	if result == nil {
		return rawUndefined
	}

	if !r.accepts(result) {
		return r.throwHeld(errOtherRuntime)
	}

	raw := result.Raw()

	// The caller keeps its reference to these values.
	if result.handle == r.context.global.handle || (result.handle == this.handle && !this.isAsync) {
		return r.exec("QJS_CloneValue", r.context.handle.raw, raw)
	}

	result.handle.disown()

	return raw
}

// handlePanicRecovery returns the value to throw after a panic in a Go function.
func handlePanicRecovery(this *This, r any) *Value {
	err := newProxyErr(0, r)

	if this.isAsync && this.promise != nil {
		errVal := this.context.NewError(err)
		defer errVal.Free()

		err = combineErrors(err, this.promise.Reject(errVal))
	}

	return this.context.NewError(err)
}

// minProxyFuncArgs is the number of arguments before those of the script:
// function ID, context ID, async flag and promise.
const minProxyFuncArgs = 4

// getProxyFuncParams extracts and validates parameters for proxy function calls.
// It parses WASM memory to extract function ID, context, arguments, and async information.
func getProxyFuncParams(
	registry *ProxyRegistry,
	mem api.Memory,
	thisRef uint64,
	argc uint32,
	argv uint32,
) (Function, *This, error) {
	args := readArgsFromWasmMem(mem, argc, argv)
	if len(args) < minProxyFuncArgs {
		return nil, nil, ErrInvalidProxyCall
	}

	functionID := args[0]         // The first argument is the function ID
	contextID := args[1]          // The second argument is the context ID
	isAsync := args[2] != 0       // The third argument is the async flag
	values := args[promiseIndex:] // The promise and the arguments of the script

	// QuickJS has passed the ownership of these values.
	handles := make([]*Value, len(values))
	for i, raw := range values {
		handles[i] = registry.context.NewValue(newManagedHandle(registry.context.runtime, raw))
	}

	goFunc, goContext := retrieveGoResources(registry, functionID, contextID)
	if goFunc == nil || goContext == nil {
		return nil, nil, ErrInvalidProxyCall
	}

	thisHandle := NewHandle(goContext.runtime, thisRef)
	if isAsync {
		thisHandle = newManagedHandle(goContext.runtime, thisRef)
	}

	return goFunc, &This{
		context: goContext,
		Value:   goContext.NewValue(thisHandle),
		args:    handles[1:],
		promise: handles[0],
		isAsync: isAsync,
	}, nil
}

// promiseIndex is the position of the promise. It is undefined for sync functions.
const promiseIndex = minProxyFuncArgs - 1

// retrieveGoResources retrieves and validates Go function and context from the registry.
func retrieveGoResources(
	registry *ProxyRegistry,
	functionID uint64,
	contextID uint64,
) (Function, *Context) {
	fn, _ := registry.Get(functionID)
	jsContext, _ := registry.Get(contextID)
	goContext, _ := jsContext.(*Context)

	goFunc, ok := fn.(*goFunction)
	if !ok {
		return nil, goContext
	}

	return goFunc.call, goContext
}

// readArgsFromWasmMem reads the argument array from WASM memory with proper validation.
// Each argument is 8 bytes (uint64) in little-endian format.
func readArgsFromWasmMem(mem api.Memory, argc uint32, argv uint32) []uint64 {
	args := make([]uint64, argc)

	for i := range argc {
		// Calculate the offset for the i-th argument
		offset := argv + (i * 8)
		data, _ := mem.Read(offset, 8)
		// Convert the 8 bytes to a uint64 (little-endian encoding)
		args[i] = binary.LittleEndian.Uint64(data)
	}

	return args
}
