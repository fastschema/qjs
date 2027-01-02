package qjs

import (
	cryptorand "crypto/rand"
	"encoding/binary"
	"fmt"
	"math"
	"math/rand/v2"
	"runtime"
	"sync"
	"unsafe"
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
	// order has all IDs, and known their positions in it. They are nil when the history is not used.
	order []uint64
	known map[uint64]int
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
		known:   make(map[uint64]int),
	}
}

// Register adds a function to the registry and returns its unique ID.
// This method is thread-safe and can be called concurrently.
func (r *ProxyRegistry) Register(fn any) uint64 {
	if fn == nil {
		return 0
	}

	// The ID of a type is odd, so that QuickJS can see that Go needs the content of the object.
	kind := uint64(0)
	if _, isType := fn.(goType); isType {
		kind = 1
	}

	r.mu.Lock()
	defer r.mu.Unlock()

	id := r.newID(kind)
	r.proxies[id] = fn

	return id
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

// newID returns an ID that nothing uses. Kind is 0 or 1.
func (r *ProxyRegistry) newID(kind uint64) uint64 {
	for {
		id := r.ids.Uint64()&(maxProxyID-1) | kind
		if _, exists := r.proxies[id]; id > 1 && !exists {
			if r.known != nil {
				r.known[id] = len(r.order)
				r.order = append(r.order, id)
			}

			return id
		}
	}
}

// position returns how many IDs were created before this one. That is the same in all runtimes that
// have done the same.
func (r *ProxyRegistry) position(id uint64) (int, bool) {
	if id <= math.MaxUint32 {
		return 0, false
	}

	r.mu.RLock()
	defer r.mu.RUnlock()

	position, ok := r.known[id]

	return position, ok
}

func (r *ProxyRegistry) forgetPositions() {
	r.mu.Lock()
	defer r.mu.Unlock()

	r.known, r.order = nil, nil
}

// positions returns for each position if the ID is in use.
func (r *ProxyRegistry) positions() []bool {
	r.mu.RLock()
	defer r.mu.RUnlock()

	used := make([]bool, len(r.order))
	for i, id := range r.order {
		_, used[i] = r.proxies[id]
	}

	return used
}

// What kind of function QuickJS calls. Keep it in sync with csrc/function.c.
const (
	functionIsAsync = 1 << iota
	// functionBorrows is set if the function only uses the arguments until it returns.
	functionBorrows
)

// goFunction is the registry entry of a function that scripts can call.
type goFunction struct {
	call Function
	// value is the Go value that was converted to the function, if there is one.
	value any
}

// callGoFunction runs the Go function that a script calls. It handles parameter extraction,
// error recovery, and result conversion between JS and Go. Argv is the address of the
// arguments, which have 8 bytes each.
func (r *Runtime) callGoFunction(thisVal uint64, argc uint32, argv uint32) uint64 {
	goFunc, call, err := r.readGoCall(thisVal, argc, argv)
	if err != nil {
		return r.throwHeld(err)
	}

	this := &call.this

	result, exception := r.runGoFunction(goFunc, this)
	// The arguments are used until here.
	defer r.calls.finish(call)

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

// runGoFunction runs the Go function while other goroutines can use the runtime.
// It returns the result, or the value to throw.
func (r *Runtime) runGoFunction(goFunc Function, this *This) (result, exception *Value) {
	returned := false

	depth := r.gate.release()

	defer func() {
		r.gate.resume(depth)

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

// minCollectSize is the smallest size of the memory that starts a garbage
// collection.
const minCollectSize = 16 << 20

// collectArguments starts a garbage collection when the memory has doubled. Go
// does not know how much memory the arguments use that it could free.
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

// goCall holds what a Go function gets from a script, so that a call needs few allocations.
type goCall struct {
	this This
	// values holds this, the promise and the arguments.
	values    [goCallValues]Value
	arguments [maxInlineArgs]*Value
	handles   *goCallHandles
	// group is the group that handles is part of. It is nil when the function only borrows its
	// arguments. The next call uses the same memory then.
	group *goCallGroup
	// next is the next one that is not used, see goCalls.
	next *goCall
}

type goCallHandles [goCallValues]Handle

// goCallGroup holds the handles of several calls that one script makes, because a finalizer takes
// longer than all the rest of a call. The values are freed when Go does not use any of them any more.
// They must be apart from goCall: the garbage collector never frees an object with a finalizer that
// refers to itself.
type goCallGroup struct {
	// calls has the finalizer, because a copy of a Value only refers to its handle.
	calls []goCallHandles
	// used is the number of calls that have handles.
	used int
	// managed is true if calls has a finalizer.
	managed bool
}

// goCalls is used while the gate is held.
type goCalls struct {
	// group is for the next calls, or nil. Block has a goCall for each call that the group has room for.
	group *goCallGroup
	block []goCall
	// borrowed is a list of memory for functions that only borrow their arguments.
	borrowed *goCall
}

const (
	maxInlineArgs = 4
	goCallValues  = 2 + maxInlineArgs
	// maxGroupCalls limits how many values stay because Go still uses another one.
	maxGroupCalls = 16
)

// newCall returns memory for the values of a call.
func (calls *goCalls) newCall(borrows bool) *goCall {
	if borrows {
		call := calls.borrowed
		if call == nil {
			return &goCall{handles: &goCallHandles{}}
		}

		calls.borrowed, call.next = call.next, nil

		return call
	}

	group := calls.group
	if group == nil || group.used == len(group.calls) {
		// Most scripts that call a function only do it once.
		size := 1
		if group != nil {
			size = min(2*len(group.calls), maxGroupCalls)
		}

		group = &goCallGroup{calls: make([]goCallHandles, size)}
		calls.group, calls.block = group, make([]goCall, size)
	}

	call := &calls.block[group.used]
	call.handles, call.group = &group.calls[group.used], group
	group.used++

	return call
}

// reset is called when the outermost call ends. So the values that the next functions get do not stay
// with the ones from before.
func (calls *goCalls) reset() {
	if calls.group != nil {
		calls.group, calls.block = nil, nil
	}
}

// readGoCall finds the function that the script calls, and reads its arguments from the memory of
// the runtime.
func (r *Runtime) readGoCall(thisRef uint64, argc, argv uint32) (Function, *goCall, error) {
	if argc < minProxyFuncArgs {
		return nil, nil, ErrInvalidProxyCall
	}

	data, ok := r.mem.mem.Read(argv, argc*Uint64ByteSize)
	if !ok {
		return nil, nil, ErrInvalidProxyCall
	}

	word := func(i int) uint64 { return binary.LittleEndian.Uint64(data[i*Uint64ByteSize:]) }

	// The first argument is the function ID, and the second one the context ID.
	entry, _ := r.registry.Get(word(0))

	goFunc, ok := entry.(*goFunction)
	if !ok || word(1) != r.context.registryID {
		return nil, nil, ErrInvalidProxyCall
	}

	// QuickJS has passed the ownership of the other values, unless the function borrows them.
	kind := word(2)
	isAsync := kind&functionIsAsync != 0
	owned := kind&functionBorrows == 0
	count := int(argc) - minProxyFuncArgs

	call := r.calls.newCall(!owned && !isAsync)
	call.this = This{
		context: r.context,
		Value:   call.set(0, thisRef, r, isAsync),
		args:    call.arguments[:0],
		promise: call.set(1, word(promiseIndex), r, owned),
		isAsync: isAsync,
	}

	if count > maxInlineArgs {
		call.this.args = make([]*Value, 0, count)
	}

	for i := range count {
		raw := word(minProxyFuncArgs + i)

		var arg *Value

		switch {
		case i < maxInlineArgs:
			arg = call.set(goCallValues-maxInlineArgs+i, raw, r, owned)
		case owned:
			arg = r.context.NewValue(newManagedHandle(r, raw))
		default:
			arg = r.context.newValue(raw)
		}

		call.this.args = append(call.this.args, arg)
	}

	return goFunc.call, call, nil
}

// promiseIndex is the position of the promise. It is undefined for sync functions.
const promiseIndex = minProxyFuncArgs - 1

func (call *goCall) set(i int, raw uint64, r *Runtime, managed bool) *Value {
	call.handles[i] = Handle{raw: raw, runtime: r, managed: managed}
	call.values[i] = Value{handle: &call.handles[i], context: r.context}

	return &call.values[i]
}

// finish is called after the function has returned. It can have kept the values, so they are freed
// when Go does not use any of them any more.
func (calls *goCalls) finish(call *goCall) {
	if call.group == nil {
		*call.handles = goCallHandles{}
		*call = goCall{handles: call.handles, next: calls.borrowed}
		calls.borrowed = call

		return
	}

	if !call.group.managed {
		for i := range call.handles {
			if call.handles[i].mustFree() {
				call.group.managed = true
				call.group.setFinalizer()

				break
			}
		}
	}

	runtime.KeepAlive(call)
}

func (group *goCallGroup) setFinalizer() {
	size := len(group.calls)

	runtime.SetFinalizer(&group.calls[0], func(first *goCallHandles) {
		for _, handles := range unsafe.Slice(first, size) {
			for i := range handles {
				handles[i].freeUnreachable()
			}
		}
	})
}
