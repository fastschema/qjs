package qjs

import (
	"context"
	"encoding/binary"
	"fmt"
	"math"
	"runtime"
	"time"
	"unsafe"
)

// Context represents a QuickJS execution context with associated runtime.
type Context struct {
	context.Context

	handle  *Handle
	runtime *Runtime
	global  *Value

	// registryID identifies the context in calls from scripts to Go.
	registryID uint64
}

func (c *Context) Call(name string, args ...uint64) *Value {
	return c.newValue(c.runtime.call(name, args...))
}

// CallUnPack delegates function calls and unpacks the result.
func (c *Context) CallUnPack(name string, args ...uint64) (uint32, uint32) {
	return c.runtime.CallUnPack(name, args...)
}

// FreeHandle releases memory associated with the given handle pointer.
func (c *Context) FreeHandle(ptr uint64) {
	c.runtime.FreeHandle(ptr)
}

// FreeJsValue releases memory associated with the JavaScript value.
func (c *Context) FreeJsValue(val uint64) {
	c.runtime.FreeJsValue(val)
}

// Malloc allocates memory in the runtime.
func (c *Context) Malloc(size uint64) uint64 {
	return c.runtime.Malloc(size)
}

// MemRead reads bytes from the memory of the runtime at the given address.
func (c *Context) MemRead(addr uint32, size uint64) []byte {
	return c.runtime.mem.MustRead(addr, size)
}

// MemWrite writes bytes to the memory of the runtime at the given address.
func (c *Context) MemWrite(addr uint32, b []byte) {
	c.runtime.mem.MustWrite(addr, b)
}

// NewProxyValue creates a new Value that represents a proxy to a Go value.
func (c *Context) NewProxyValue(v any) *Value {
	proxyID := c.runtime.registry.Register(v)

	return c.Call("QJS_NewProxyValue", c.Raw(), proxyID)
}

// NewStringHandle creates a Value from a string using runtime handle.
func (c *Context) NewStringHandle(v string) *Value {
	handle := c.runtime.NewStringHandle(v)

	return c.NewValue(handle)
}

// NewBytes creates a Value from a byte slice.
func (c *Context) NewBytes(v []byte) *Value {
	return c.NewValue(c.runtime.NewBytesHandle(v))
}

// String returns the string representation of the Context.
func (c *Context) String() string {
	return fmt.Sprintf("Context(%p)", c.handle)
}

// Raw returns the raw handle value for low-level operations.
func (c *Context) Raw() uint64 {
	return c.handle.raw
}

// Load loads a JavaScript module without evaluating it.
func (c *Context) Load(file string, flags ...EvalOptionFunc) (*Value, error) {
	return load(c, file, flags...)
}

// Eval evaluates a script within the current context.
func (c *Context) Eval(file string, flags ...EvalOptionFunc) (*Value, error) {
	return eval(c, file, flags...)
}

// Compile compiles a script into bytecode.
func (c *Context) Compile(file string, flags ...EvalOptionFunc) ([]byte, error) {
	return compile(c, file, flags...)
}

// Global returns the global object. It must not be freed.
func (c *Context) Global() *Value {
	return c.global
}

// SetFunc sets a function with given name in the global object.
func (c *Context) SetFunc(name string, fn Function) {
	jsFn := c.Function(fn)
	global := c.Global()
	global.SetPropertyStr(name, jsFn)
}

// SetAsyncFunc sets an async function with given name in the global object.
func (c *Context) SetAsyncFunc(name string, fn AsyncFunction) {
	jsFn := c.Function(func(this *This) (*Value, error) {
		fn(this)

		return this.context.NewUndefined(), nil
	}, true)
	global := c.Global()
	global.SetPropertyStr(name, jsFn)
}

// ParseJSON parses given JSON string and returns an object value.
func (c *Context) ParseJSON(v string) *Value {
	return c.create(func() uint64 {
		return c.runtime.callWithString("QJS_ParseJSON", 1, v, c.Raw())
	})
}

// NewValue creates a new Value wrapper around the given handle.
func (c *Context) NewValue(handle *Handle) *Value {
	return &Value{context: c, handle: handle}
}

// NewUninitialized creates a new uninitialized JavaScript value.
func (c *Context) NewUninitialized() *Value {
	return c.Call("JS_NewUninitialized")
}

// NewNull creates a new null JavaScript value.
func (c *Context) NewNull() *Value {
	return c.newValue(rawNull)
}

// NewUndefined creates a new undefined JavaScript value.
func (c *Context) NewUndefined() *Value {
	return c.newValue(rawUndefined)
}

// NewDate creates a new JavaScript Date object from the given time.
func (c *Context) NewDate(t *time.Time) *Value {
	return c.createWith("JS_NewDate", c.Raw(), math.Float64bits(float64(t.UnixMilli())))
}

// NewBool creates a new JavaScript boolean value.
func (c *Context) NewBool(b bool) *Value {
	return c.createSimple(rawBool(b))
}

// NewUint32 creates a new JavaScript number from uint32.
func (c *Context) NewUint32(v uint32) *Value {
	return c.createSimple(rawInt(int64(v)))
}

// NewInt32 creates a new JavaScript number from int32.
func (c *Context) NewInt32(v int32) *Value {
	return c.createSimple(rawInt(int64(v)))
}

// NewInt64 creates a new JavaScript number from int64.
func (c *Context) NewInt64(v int64) *Value {
	return c.createSimple(rawInt(v))
}

// NewBigInt64 creates a new JavaScript BigInt from int64.
func (c *Context) NewBigInt64(v int64) *Value {
	return c.createWith("QJS_NewBigInt64", c.Raw(), uint64(v))
}

// NewBigUint64 creates a new JavaScript BigInt from uint64.
func (c *Context) NewBigUint64(v uint64) *Value {
	return c.createWith("QJS_NewBigUint64", c.Raw(), v)
}

// NewFloat64 creates a new JavaScript number from float64.
func (c *Context) NewFloat64(v float64) *Value {
	return c.createSimple(rawFloat(v))
}

// NewString creates a new JavaScript string value.
func (c *Context) NewString(v string) *Value {
	return c.create(func() uint64 {
		return c.runtime.callWithString("QJS_NewStringLen", 1, v, c.Raw())
	})
}

// NewObject creates a new empty JavaScript object.
func (c *Context) NewObject() *Value {
	return c.createWith("JS_NewObject", c.Raw())
}

// NewArray creates a new empty JavaScript array.
func (c *Context) NewArray() *Array {
	return &Array{Value: c.createWith("JS_NewArray", c.Raw())}
}

// NewMap creates a new JavaScript Map object.
func (c *Context) NewMap() *Map {
	m := c.Global().GetPropertyStr("Map")
	defer m.Free()

	val := c.Call("JS_CallConstructor", c.Raw(), m.Raw(), 0, 0)

	return NewMap(val)
}

// NewSet creates a new JavaScript Set object.
func (c *Context) NewSet() *Set {
	s := c.Global().GetPropertyStr("Set")
	defer s.Free()

	val := c.Call("JS_CallConstructor", c.Raw(), s.Raw(), 0, 0)

	return NewSet(val)
}

// NewAtom creates a new Atom from the given string.
func (c *Context) NewAtom(v string) Atom {
	atom := c.runtime.callWithString("JS_NewAtomLen", 1, v, c.Raw())

	return Atom{context: c, Value: c.NewValue(NewHandle(c.runtime, atom))}
}

// NewAtomIndex creates a new Atom with the given index.
func (c *Context) NewAtomIndex(index int64) Atom {
	return Atom{
		context: c,
		Value:   c.Call("QJS_NewAtomUInt32", c.Raw(), uint64(index)),
	}
}

// NewArrayBuffer creates a new JavaScript ArrayBuffer with the given binary data.
func (c *Context) NewArrayBuffer(binaryData []byte) *Value {
	return c.create(func() uint64 {
		data := unsafe.String(unsafe.SliceData(binaryData), len(binaryData))

		return c.runtime.callWithString("QJS_NewArrayBufferCopy", 1, data, c.Raw())
	})
}

// NewError creates a new JavaScript Error object from Go error.
func (c *Context) NewError(e error) *Value {
	return c.orUndefined(func() *Value {
		errVal := c.Call("JS_NewError", c.Raw())
		errVal.SetPropertyStr("message", c.NewString(e.Error()))
		c.Call("QJS_AttachGoValue", c.Raw(), errVal.Raw(), c.runtime.registry.Register(e))

		return errVal
	})
}

// HasException returns true if there is a pending exception.
func (c *Context) HasException() bool {
	return c.Call("JS_HasException", c.Raw()).Bool()
}

// Exception returns and clears the current pending exception.
func (c *Context) Exception() error {
	val := c.Call("JS_GetException", c.Raw())
	defer val.Free()

	return val.Exception()
}

// Throw throws a value as an exception. It takes ownership of v.
func (c *Context) Throw(v *Value) *Value {
	c.runtime.mustAccept(v)
	v.handle.disown()

	return c.Call("JS_Throw", c.Raw(), v.Raw())
}

// ThrowError throws an exception with the given error.
func (c *Context) ThrowError(err error) *Value {
	return c.Throw(c.NewError(err))
}

// ThrowSyntaxError throws syntax error with given cause.
func (c *Context) ThrowSyntaxError(format string, args ...any) *Value {
	cause := fmt.Sprintf(format, args...)

	causePtr := c.runtime.NewStringHandle(cause)
	defer causePtr.Free()

	return c.Call("QJS_ThrowSyntaxError", c.Raw(), causePtr.Raw())
}

// ThrowTypeError throws type error with given cause.
func (c *Context) ThrowTypeError(format string, args ...any) *Value {
	cause := fmt.Sprintf(format, args...)

	causePtr := c.runtime.NewStringHandle(cause)
	defer causePtr.Free()

	return c.Call("QJS_ThrowTypeError", c.Raw(), causePtr.Raw())
}

// ThrowReferenceError throws reference error with given cause.
func (c *Context) ThrowReferenceError(format string, args ...any) *Value {
	cause := fmt.Sprintf(format, args...)

	causePtr := c.runtime.NewStringHandle(cause)
	defer causePtr.Free()

	return c.Call("QJS_ThrowReferenceError", c.Raw(), causePtr.Raw())
}

// ThrowRangeError throws range error with given cause.
func (c *Context) ThrowRangeError(format string, args ...any) *Value {
	cause := fmt.Sprintf(format, args...)

	causePtr := c.runtime.NewStringHandle(cause)
	defer causePtr.Free()

	return c.Call("QJS_ThrowRangeError", c.Raw(), causePtr.Raw())
}

// ThrowInternalError throws internal error with given cause.
func (c *Context) ThrowInternalError(format string, args ...any) *Value {
	cause := fmt.Sprintf(format, args...)

	causePtr := c.runtime.NewStringHandle(cause)
	defer causePtr.Free()

	return c.Call("QJS_ThrowInternalError", c.Raw(), causePtr.Raw())
}

// Function creates a JavaScript function that wraps the given Go function.
//
// The arguments of the function (This.Args) are freed when Go does not use them any
// more. Call Free to free a large argument at once.
func (c *Context) Function(fn Function, isAsyncs ...bool) *Value {
	kind := uint64(0)
	if len(isAsyncs) > 0 && isAsyncs[0] {
		kind = functionIsAsync
	}

	return c.newFunction(&goFunction{call: fn}, kind)
}

// Invoke invokes a function with given this value and arguments.
func (c *Context) Invoke(fn *Value, this *Value, args ...*Value) (value *Value, err error) {
	// More calls with defer would make this much slower.
	defer recoverFailure(&value, &err)

	if !c.runtime.accepts(fn, this) || !c.runtime.accepts(args...) {
		return nil, errOtherRuntime
	}

	if len(args) > maxDirectArgs {
		return c.invokeMany(fn, this, args)
	}

	direct := [minDirectArgs + maxDirectArgs]uint64{c.Raw(), fn.Raw(), this.Raw(), uint64(len(args))}
	for i, arg := range args {
		direct[minDirectArgs+i] = arg.Raw() //nolint:gosec // There are not more than maxDirectArgs.
	}

	raw, exception := c.callDirect(direct[:])

	runtime.KeepAlive(fn)
	runtime.KeepAlive(this)
	runtime.KeepAlive(args)

	if exception != nil {
		return nil, exception.takeException()
	}

	return c.checkResult(raw)
}

// invokeMany is Invoke for more than maxDirectArgs arguments.
func (c *Context) invokeMany(fn *Value, this *Value, args []*Value) (*Value, error) {
	defer runtime.KeepAlive(fn)
	defer runtime.KeepAlive(this)
	defer runtime.KeepAlive(args)

	argc, argvPtr := createJsCallArgs(c, args...)
	defer c.FreeHandle(argvPtr)

	return c.callJS("QJS_Call", c.Raw(), fn.Raw(), this.Raw(), argc, argvPtr)
}

// QJS_CallDirect takes the context, the function, this, the number of arguments and then the
// arguments, if there are not more than maxDirectArgs.
const (
	minDirectArgs = 4
	maxDirectArgs = 12
)

func (c *Context) callDirect(args []uint64) (uint64, *Value) {
	r := c.runtime

	r.begin()
	defer r.end()

	raw := r.run(r.instance.image.callDirect, args...)
	if isExceptionRaw(raw) {
		return raw, r.exceptionHeld()
	}

	return raw, nil
}

// createJsCallArgs marshals Go Value arguments to the memory of the runtime for JavaScript calls.
func createJsCallArgs(c *Context, args ...*Value) (uint64, uint64) {
	var argvPtr uint64

	argc := uint64(len(args))
	if argc > 0 {
		argvBytes := make([]byte, Uint64ByteSize*argc)
		for i, v := range args {
			// Pack 64-bit JSValue handles in little-endian format
			binary.LittleEndian.PutUint64(argvBytes[i*Uint64ByteSize:], v.Raw())
		}

		// Allocate and write argument array to memory
		argvPtr = c.Malloc(uint64(len(argvBytes)))
		c.MemWrite(uint32(argvPtr), argvBytes)
	}

	return argc, argvPtr
}
