package qjs

import (
	"errors"
	"fmt"
	"math"
	"math/big"
	"runtime"
	"time"
	"unsafe"
)

type (
	Function      func(ctx *This) (*Value, error)
	AsyncFunction func(ctx *This)
	JSAtom        uint32
)

type Value struct {
	handle  *Handle
	context *Context
}

type This struct {
	*Value

	context *Context
	args    []*Value
	promise *Value
	isAsync bool
}

type JSPropertyEnum struct {
	isEnumerable bool
	atom         JSAtom
}

const jsPropertyEnumSize = uint32(unsafe.Sizeof(JSPropertyEnum{}))

// Atom represents a JavaScript atom:
// Object property names and some strings are stored as Atoms (unique strings) to save memory and allow fast comparison.
type Atom struct {
	*Value

	context *Context
}

type OwnProperty struct {
	isEnumerable bool
	atom         Atom
}

func (p OwnProperty) String() string {
	return p.atom.String()
}

func (t *This) Context() *Context {
	return t.context
}

func (t *This) Args() []*Value {
	return t.args
}

func (t *This) Promise() *Value {
	return t.promise
}

func (t *This) IsAsync() bool {
	return t.isAsync
}

func (a Atom) Free() {
	a.context.Call("JS_FreeAtom", a.context.Raw(), a.Raw())
}

func (a Atom) String() string {
	return a.context.stringOf("QJS_TextOfAtom", a.Raw())
}

func (a Atom) ToValue() *Value {
	return a.context.Call("JS_AtomToValue", a.context.Raw(), a.Raw())
}

func (v *Value) Handle() *Handle {
	return v.handle
}

func (v *Value) Raw() uint64 {
	if v == nil || v.handle == nil {
		return 0
	}

	return v.handle.raw
}

func (v *Value) Free() {
	if v != nil && v.Raw() != 0 {
		v.context.FreeJsValue(v.handle.raw)
		v.handle.raw = 0
	}
}

func (v *Value) Context() *Context {
	return v.context
}

func (v *Value) Ctx() uint64 {
	return v.context.Raw()
}

func (v *Value) Call(name string, args ...uint64) *Value {
	defer runtime.KeepAlive(v)

	return v.context.Call(name, args...)
}

func (v *Value) Clone() *Value {
	return v.Call("QJS_CloneValue", v.Ctx(), v.Raw())
}

// Type returns the name of the type of the value.
func (v *Value) Type() string {
	kind := v.kind()

	switch kind {
	case kindNumber:
		switch {
		case v.IsNaN():
			return "NaN"
		case v.IsInfinity():
			return "Infinity"
		}
	case kindFunction:
		if v.IsConstructor() {
			return "Constructor" + v.constructorName()
		}
	case kindOther:
		if v.IsUninitialized() {
			return "Uninitialized"
		}
	}

	if name, ok := kindNames[kind]; ok {
		return name
	}

	return "unknown"
}

func (v *Value) NewUndefined() *Value {
	return v.context.NewUndefined()
}

// GetOwnPropertyNames returns the names of the properties of the value.
func (v *Value) GetOwnPropertyNames() (_ []string, err error) {
	pList := v.GetOwnProperties()

	names := make([]string, len(pList))

	for i := range names {
		names[i] = pList[i].String()
		pList[i].atom.Free()
	}

	return names, nil
}

func (v *Value) GetOwnProperties() []OwnProperty {
	properties, _ := v.ownProperties("QJS_GetOwnPropertyNames")

	return properties
}

func (v *Value) GetProperty(name *Value) *Value {
	v.context.runtime.mustAccept(name)

	defer runtime.KeepAlive(name)

	atom := v.Call("JS_ValueToAtom", v.Ctx(), name.Raw())
	defer func() { v.Call("JS_FreeAtom", v.Ctx(), atom.Raw()) }()

	return v.Call("JS_GetProperty", v.Ctx(), v.Raw(), atom.Raw())
}

// SetProperty sets the value of the property with the given name.
// It takes ownership of val, so val must not be freed. The name is not consumed.
func (v *Value) SetProperty(name, val *Value) {
	v.context.runtime.mustAccept(name, val)

	defer runtime.KeepAlive(name)

	atom := v.Call("JS_ValueToAtom", v.Ctx(), name.Raw())
	defer func() { v.Call("JS_FreeAtom", v.Ctx(), atom.Raw()) }()

	val.handle.disown()
	v.Call("JS_SetProperty", v.Ctx(), v.Raw(), atom.Raw(), val.Raw())
}

// GetPropertyStr returns the value of the property with the given name.
// The value must be freed.
func (v *Value) GetPropertyStr(name string) *Value {
	defer runtime.KeepAlive(v)

	raw := v.context.runtime.callWithString("QJS_GetPropertyStrLen", 2, name, v.Ctx(), v.Raw())

	return v.context.newValue(raw)
}

// SetPropertyStr sets the value of the property with the given name.
// It takes ownership of val, so val must not be freed.
func (v *Value) SetPropertyStr(name string, val *Value) {
	if val != nil {
		v.context.runtime.mustAccept(val)

		defer runtime.KeepAlive(v)

		val.handle.disown()
		v.context.runtime.callWithString("QJS_SetPropertyStrLen", 2, name, v.Ctx(), v.Raw(), val.Raw())
	}
}

// HasPropertyIndex returns true if the value has the property with the given index.
func (v *Value) HasPropertyIndex(index int64) bool {
	prop := v.context.NewAtomIndex(index)
	defer prop.Free()

	return v.Call("JS_HasProperty", v.Ctx(), v.Raw(), prop.Raw()).Bool()
}

// HasProperty returns true if the value has the property with the given name.
func (v *Value) HasProperty(name string) bool {
	prop := v.context.NewAtom(name)
	defer prop.Free()

	return v.Call("JS_HasProperty", v.Ctx(), v.Raw(), prop.Raw()).Bool()
}

// DeleteProperty deletes the property with the given name.
func (v *Value) DeleteProperty(name string) bool {
	prop := v.context.NewAtom(name)
	defer prop.Free()

	return v.Call("JS_DeleteProperty", v.Ctx(), v.Raw(), prop.Raw(), uint64(1)).Bool()
}

// Invoke call the object's method with the given name and arguments.
func (v *Value) Invoke(fname string, args ...any) (_ *Value, err error) {
	jsArgs := make([]*Value, len(args))
	for i, arg := range args {
		if jsArgs[i], err = ToJsValue(v.context, arg); err != nil {
			return nil, err
		}
		defer jsArgs[i].Free()
	}

	return v.InvokeJS(fname, jsArgs...)
}

// InvokeJS call the object's method with the given name and JS arguments.
func (v *Value) InvokeJS(fname string, args ...*Value) (value *Value, err error) {
	defer recoverFailure(&value, &err)

	if !v.IsObject() {
		return v.NewUndefined(), ErrCallFuncOnNonObject
	}

	fn := v.GetPropertyStr(fname)
	defer fn.Free()

	if !fn.IsFunction() {
		return v.NewUndefined(), fmt.Errorf("JS property '%s' is not a function", fname)
	}

	return v.context.Invoke(fn, v, args...)
}

// SetPropertyIndex sets the value of the property with the given index.
// It takes ownership of val, so val must not be freed.
func (v *Value) SetPropertyIndex(index int64, val *Value) {
	v.context.runtime.mustAccept(val)

	val.handle.disown()
	v.Call("JS_SetPropertyUint32", v.Ctx(), v.Raw(), uint64(index), val.Raw())
}

// GetPropertyIndex returns the value of the property with the given index.
func (v *Value) GetPropertyIndex(index int64) *Value {
	return v.Call("QJS_GetPropertyUint32", v.Ctx(), v.Raw(), uint64(index))
}

// Len returns the length of the array.
func (v *Value) Len() int64 {
	l := v.GetPropertyStr("length")
	defer l.Free()

	return l.Int64()
}

// ByteLen returns the length of the ArrayBuffer.
func (v *Value) ByteLen() int64 {
	l := v.GetPropertyStr("byteLength")
	defer l.Free()

	return l.Int64()
}

// ToByteArray returns a copy of the bytes of the ArrayBuffer.
func (v *Value) ToByteArray() []byte {
	defer runtime.KeepAlive(v)

	data, exception := v.context.runtime.callBytes("QJS_GetArrayBuffer", v.Ctx(), v.Raw())
	if exception != nil {
		exception.Free()

		return nil
	}

	if len(data) == 0 {
		return nil
	}

	return data
}

// Exception returns the value as an error, with the stack if it has one.
//
// If the JavaScript error was created from a Go error, errors.Is and errors.As find
// that error.
func (v *Value) Exception() error {
	message := v.String()

	stack := v.GetPropertyStr("stack")
	if stack.isException() {
		// Drop the exception. Only the message of v is needed.
		v.context.Call("JS_GetException", v.Ctx()).Free()
	} else {
		defer stack.Free()

		if stack.IsString() {
			message += "\n" + stack.String()
		}
	}

	if entry, _ := v.goValue(); entry != nil {
		if cause, ok := entry.(error); ok {
			return &jsError{message: message, cause: cause}
		}
	}

	return errors.New(message)
}

func (v *Value) IsNumber() bool {
	return v.kind() == kindNumber
}

// IsNaN returns true if the value is the number NaN.
func (v *Value) IsNaN() bool {
	return rawTag(v.Raw()) == tagFloat64 && math.IsNaN(v.Float64())
}

// IsInfinity returns true if the value is the number Infinity.
func (v *Value) IsInfinity() bool {
	return rawTag(v.Raw()) == tagFloat64 && math.IsInf(v.Float64(), 1)
}

func (v *Value) IsBigInt() bool {
	return v.kind() == kindBigInt
}

func (v *Value) IsDate() bool {
	return v.kind() == kindDate
}

func (v *Value) IsBool() bool {
	return v.kind() == kindBool
}

func (v *Value) IsNull() bool {
	return v.kind() == kindNull
}

func (v *Value) IsUndefined() bool {
	return v.kind() == kindUndefined
}

func (v *Value) IsUninitialized() bool {
	return rawTag(v.Raw()) == tagUninitialized
}

func (v *Value) IsString() bool {
	return v.kind() == kindString
}

func (v *Value) IsSymbol() bool {
	return v.kind() == kindSymbol
}

func (v *Value) IsQJSProxyValue() bool {
	return v.kind() == kindProxyValue
}

func (v *Value) IsObject() bool {
	return rawTag(v.Raw()) == tagObject
}

func (v *Value) IsArray() bool {
	return v.kind() == kindArray
}

func (v *Value) IsError() bool {
	return v.kind() == kindError
}

func (v *Value) IsFunction() bool {
	return v.kind() == kindFunction
}

func (v *Value) IsConstructor() bool {
	return v.Call("QJS_IsConstructor", v.Ctx(), v.Raw()).handle.Bool()
}

func (v *Value) IsPromise() bool {
	return v.kind() == kindPromise
}

// Resolve resolves a promise with the given arguments.
// This method is intended for use with Go function bindings (this.Promise() in async Go functions).
// It will NOT work with native JavaScript promises created via "new Promise()".
// For native JS promises, use direct function calls or Promise.withResolvers instead.
func (v *Value) Resolve(args ...*Value) (err error) {
	defer recoverFailure(nil, &err)

	if v.IsPromise() {
		result, err := v.InvokeJS("resolve", args...)
		if err != nil {
			return err
		}

		result.Free()
	}

	return nil
}

// Reject rejects a promise with the given arguments.
// This method is intended for use with Go function bindings (this.Promise() in async Go functions).
// It will NOT work with native JavaScript promises created via "new Promise()".
// For native JS promises, use direct function calls or Promise.withResolvers instead.
func (v *Value) Reject(args ...*Value) (err error) {
	defer recoverFailure(nil, &err)

	if v.IsPromise() {
		result, err := v.InvokeJS("reject", args...)
		if err != nil {
			return err
		}

		result.Free()
	}

	return nil
}

// Await waits until the promise is settled and returns its result.
// It takes ownership of the promise: v must not be used after this call, and
// calling v.Free has no effect.
func (v *Value) Await() (value *Value, err error) {
	defer recoverFailure(&value, &err)

	if !v.IsPromise() {
		return nil, newInvalidJsInputErr("Promise", v)
	}

	raw := v.Raw()
	v.handle.raw = 0

	return v.context.callJS("QJS_Await", v.Ctx(), raw)
}

func (v *Value) IsMap() bool {
	return v.kind() == kindMap
}

func (v *Value) IsSet() bool {
	return v.kind() == kindSet
}

// IsGlobalInstanceOf checks if the value is an instance of the given global constructor.
func (v *Value) IsGlobalInstanceOf(name string) bool {
	ctor := v.context.Global().GetPropertyStr(name)
	defer ctor.Free()

	if !ctor.IsObject() {
		return false
	}

	instanceOf := v.Call("QJS_IsInstanceOf", v.Ctx(), v.Raw(), ctor.Raw())

	return instanceOf.handle.Bool()
}

// IsByteArray return true if the value is array buffer.
func (v *Value) IsByteArray() bool {
	return v.kind() == kindArrayBuffer
}

// Object returns the object value of the value.
func (v *Value) Object() *Value {
	return v.Call("JS_ToObject", v.Ctx(), v.Raw())
}

// ForEach calls the given function for each property that Object.keys returns.
// The key and the value are freed after the call, except for functions.
func (v *Value) ForEach(fn func(key *Value, value *Value)) {
	if !v.IsObject() {
		return
	}

	_ = v.eachProperty(func(key, value *Value) bool {
		if value.IsFunction() {
			value = value.keep()
		}

		fn(key, value)

		return true
	})
}

func (v *Value) Bytes() []byte {
	return v.handle.Bytes()
}

// String returns the value as a string, like String(value) in JavaScript.
// An object that can not be converted is "[object Object]".
func (v *Value) String() string {
	defer runtime.KeepAlive(v)

	return v.context.stringOf("QJS_Text", v.Raw())
}

// JSONStringify returns the JSON string representation of the value.
func (v *Value) JSONStringify() (_ string, err error) {
	defer recoverFailure(nil, &err)
	defer runtime.KeepAlive(v)

	text, exception := v.context.runtime.callText("QJS_TextOfJSON", v.Ctx(), v.Raw())
	if exception != nil {
		defer exception.Free()

		return "", fmt.Errorf("failed to stringify JS value: %w", exception.Exception())
	}

	return text, nil
}

// DateTime returns the date value of the value.
func (v *Value) DateTime(tzs ...string) *time.Time {
	var loc *time.Location
	if len(tzs) > 0 && tzs[0] != "" {
		loc = ParseTimezone(tzs[0])
	} else {
		loc = time.Local
	}

	if !v.IsDate() {
		return nil
	}

	t, ok := v.epochTime()
	if !ok {
		return nil
	}

	t = t.In(loc)

	return &t
}

// Bool returns the boolean value of the value.
func (v *Value) Bool() bool {
	if number, ok := v.smallInt(); ok {
		return number != 0
	}

	return v.Call("JS_ToBool", v.Ctx(), v.Raw()).handle.Bool()
}

// Int32 returns the int32 value of the value.
// in c int is 32 bit, but in go it is depends on the architecture.
func (v *Value) Int32() int32 {
	if number, ok := v.smallInt(); ok {
		return number
	}

	return v.Call("QJS_ToInt32", v.Ctx(), v.Raw()).handle.Int32()
}

func (v *Value) Int64() int64 {
	if number, ok := v.smallInt(); ok {
		return int64(number)
	}

	return v.Call("QJS_ToInt64", v.Ctx(), v.Raw()).handle.Int64()
}

// Uint32 returns the uint32 value of the value.
func (v *Value) Uint32() uint32 {
	if number, ok := v.smallInt(); ok {
		return uint32(number)
	}

	return v.Call("QJS_ToUint32", v.Ctx(), v.Raw()).handle.Uint32()
}

// Float64 returns the float64 value of the value.
func (v *Value) Float64() float64 {
	if tag := rawTag(v.Raw()); tag == tagFloat64 || tag == tagInt || tag == tagBool {
		v.smallInt() // checks the runtime

		return rawNumber(v.Raw())
	}

	return v.Call("QJS_ToFloat64", v.Ctx(), v.Raw()).handle.Float64()
}

// BigInt returns the big.Int value of the value.
func (v *Value) BigInt() *big.Int {
	if !v.IsBigInt() {
		return nil
	}

	val, _ := new(big.Int).SetString(v.String(), 10)

	return val
}

// ToArray returns the array value of the value. DO NOT FREE.
func (v *Value) ToArray() (*Array, error) {
	if !v.IsArray() {
		return nil, fmt.Errorf("expected JS array, got %s=%s", v.Type(), v.String())
	}

	return NewArray(v), nil
}

// ToMap returns the map value of the value. DO NOT FREE.
func (v *Value) ToMap() *Map {
	if !v.IsMap() {
		return nil
	}

	return NewMap(v)
}

// ToSet returns the set value of the value. DO NOT FREE.
func (v *Value) ToSet() *Set {
	if !v.IsSet() {
		return nil
	}

	return NewSet(v)
}

// New creates a new instance of the value as a constructor with the given arguments.
func (v *Value) New(args ...*Value) *Value {
	return v.CallConstructor(args...)
}

// CallConstructor calls the constructor with the given arguments.
func (v *Value) CallConstructor(args ...*Value) *Value {
	if !v.IsConstructor() {
		return v.context.NewError(ErrObjectNotAConstructor)
	}

	defer runtime.KeepAlive(args)

	argc, argvPtr := createJsCallArgs(v.context, args...)
	defer v.context.FreeHandle(argvPtr)

	return v.Call("JS_CallConstructor", v.Ctx(), v.Raw(), argc, argvPtr)
}
