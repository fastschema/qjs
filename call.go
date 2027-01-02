package qjs

import (
	"bytes"
	"encoding/binary"
	"fmt"
)

// create calls a C function that creates a value. When the runtime is closed or
// not usable, the value is undefined. Goroutines that finish late can then still
// create a value for Promise().Resolve, which returns an error.
func (c *Context) create(fn func() uint64) *Value {
	return c.orUndefined(func() *Value { return c.newValue(fn()) })
}

// createSimple returns a value that QuickJS does not have to create.
func (c *Context) createSimple(raw uint64) *Value {
	if !c.runtime.IsUsable() {
		raw = rawUndefined
	}

	return c.newValue(raw)
}

// newValue creates a value with its handle.
func (c *Context) newValue(raw uint64) *Value {
	value := &struct {
		handle Handle
		value  Value
	}{handle: Handle{raw: raw, runtime: c.runtime}}
	value.value = Value{handle: &value.handle, context: c}

	return &value.value
}

// orUndefined returns the result of fn, or undefined if the runtime is not usable.
func (c *Context) orUndefined(fn func() *Value) (value *Value) {
	var err error

	defer func() {
		if err != nil {
			value = c.NewUndefined()
		}
	}()
	defer recoverFailure(nil, &err)

	return fn()
}

func (c *Context) createWith(name string, args ...uint64) *Value {
	return c.create(func() uint64 { return c.runtime.call(name, args...) })
}

// callJS calls a C function that returns a JavaScript value, and turns an
// exception into an error.
func (c *Context) callJS(name string, args ...uint64) (*Value, error) {
	raw, exception := c.runtime.callAndCatch(name, isExceptionRaw, args...)
	if exception != nil {
		return nil, exception.takeException()
	}

	return c.checkResult(raw)
}

// takeException returns the error for the value and frees it.
func (v *Value) takeException() error {
	defer v.Free()

	return v.Exception()
}

// checkResult returns the value, or the error if the value is one.
func (c *Context) checkResult(raw uint64) (*Value, error) {
	value := c.newValue(raw)
	if value.IsError() {
		return nil, value.takeException()
	}

	return value, nil
}

// stringOf calls a C function that returns the string for a value or an atom.
func (c *Context) stringOf(name string, raw uint64) string {
	text, exception := c.runtime.callText(name, c.Raw(), raw)
	if exception != nil {
		exception.Free()
	}

	return text
}

func isExceptionRaw(raw uint64) bool { return raw == rawException }

func isNullPtr(raw uint64) bool { return uint32(raw) == NullPtr }

func (c *Context) newFunction(fn *goFunction, kind uint64) *Value {
	// The JavaScript function owns the ID.
	fnID := c.runtime.registry.Register(fn)

	return c.Call("QJS_CreateFunctionProxy", c.Raw(), fnID, c.registryID, kind)
}

func (r *Runtime) call(name string, args ...uint64) uint64 {
	r.begin()
	defer r.end()

	return r.exec(name, args...)
}

// callAndCatch calls a C function. If failed returns true for the result, it also
// returns the exception, before another goroutine can use the runtime.
func (r *Runtime) callAndCatch(name string, failed func(uint64) bool, args ...uint64) (uint64, *Value) {
	r.begin()
	defer r.end()

	raw := r.exec(name, args...)
	if !failed(raw) {
		return raw, nil
	}

	return raw, r.exceptionHeld()
}

func (r *Runtime) exceptionHeld() *Value {
	exception := r.exec("JS_GetException", r.context.handle.raw)

	return r.context.NewValue(NewHandle(r, exception))
}

// callWithString calls a C function that takes a string at position pos of its
// arguments, followed by the length of the string.
func (r *Runtime) callWithString(name string, pos int, data string, args ...uint64) uint64 {
	var list [8]uint64

	all := append(list[:0], args[:pos]...)

	r.begin()
	defer r.end()

	// A short string needs no memory.
	if len(data) < textSize {
		text := &r.instance.control.text
		text[copy(text[:], data)] = StringTerminator
		r.addData(data)
		all = append(all, textAddress, uint64(len(data)))

		return r.exec(name, append(all, args[pos:]...)...)
	}

	ptr := r.copyHeld(data)
	all = append(all, ptr, uint64(len(data)))
	result := r.exec(name, append(all, args[pos:]...)...)
	r.freeMemoryHeld(ptr)

	return result
}

// callText calls a C function that returns a string as qjs_text in csrc/convert.c does. When
// the function returned 0, callText returns the exception.
func (r *Runtime) callText(name string, args ...uint64) (string, *Value) {
	r.begin()
	defer r.end()

	result := r.exec(name, args...)
	if result == 0 {
		return "", r.exceptionHeld()
	}

	memory := r.instance.control.args[1]
	text := string(r.resultHeld(result))

	if memory != 0 {
		r.run(r.instance.image.freeText, r.context.handle.raw, memory)
	}

	return text, nil
}

// resultHeld returns the data at the address in the upper half of the result. It is only valid
// until the next call into QuickJS.
func (r *Runtime) resultHeld(result uint64) []byte {
	data, ok := r.mem.mem.Read(uint32(result>>tagShift), uint32(result))
	if !ok {
		panic(ErrIndexOutOfRange)
	}

	return data
}

// callBytes calls a C function that returns a packed pointer to data, and returns a copy. When
// the function returned NULL, callBytes returns the exception.
func (r *Runtime) callBytes(name string, args ...uint64) ([]byte, *Value) {
	r.begin()
	defer r.end()

	packed := r.exec(name, args...)
	if packed == 0 {
		return nil, r.exceptionHeld()
	}

	data := bytes.Clone(r.unpackHeld(packed))
	r.freeMemoryHeld(packed)

	return data, nil
}

// exec calls a C function between begin and end.
func (r *Runtime) exec(name string, args ...uint64) uint64 {
	return r.run(r.instance.function(name), args...)
}

// run is like exec, but the function is known already.
func (r *Runtime) run(function imageFunction, args ...uint64) uint64 {
	hasHistory := !r.history.stopped.Load()
	if hasHistory {
		r.addCall(function, args)
	}

	result, err := r.instance.call(&r.option, function, args)
	if err != nil {
		panic(r.fail("failed to call "+function.name, err))
	}

	if hasHistory {
		r.addWord(result)
	}

	return result
}

func (r *Runtime) mallocHeld(size uint64) uint64 {
	return r.exec("malloc", size)
}

func (r *Runtime) freeMemoryHeld(ptr uint64) {
	if ptr != 0 {
		r.exec("free", ptr)
	}
}

// copyHeld copies the data and a null terminator to new memory.
func (r *Runtime) copyHeld(data string) uint64 {
	ptr := r.mallocHeld(uint64(len(data)) + 1)
	if ptr == 0 {
		panic(fmt.Errorf("failed to allocate %d bytes of memory", len(data)+1))
	}

	memory, ok := r.mem.mem.Read(uint32(ptr), uint32(len(data))+1)
	if !ok {
		panic(ErrIndexOutOfRange)
	}

	memory[copy(memory, data)] = StringTerminator
	r.addData(data)

	return ptr
}

// unpackHeld returns the data of a packed pointer. It is only valid until the next
// call into QuickJS.
func (r *Runtime) unpackHeld(packed uint64) []byte {
	value, ok := r.mem.mem.ReadUint64(uint32(packed))
	if !ok {
		panic(ErrIndexOutOfRange)
	}

	data, ok := r.mem.mem.Read(uint32(value>>tagShift), uint32(value))
	if !ok {
		panic(ErrIndexOutOfRange)
	}

	return data
}

// freeHeld frees QuickJS, unless a call that waits for a Go function still needs it.
func (r *Runtime) freeHeld() {
	defer r.failure.CompareAndSwap(nil, &errClosedRuntime)

	if r.gate.depth == 1 {
		r.exec("QJS_Free", r.handle.raw)
	}
}

// callEntries calls a C function that returns a packed list of properties. When
// the function returned NULL, callEntries returns the exception.
func (r *Runtime) callEntries(name string, args ...uint64) ([]JSPropertyEnum, *Value) {
	r.begin()
	defer r.end()

	packed := r.exec(name, args...)
	if packed == 0 {
		return nil, r.exceptionHeld()
	}
	defer r.freeMemoryHeld(packed)

	value, ok := r.mem.mem.ReadUint64(uint32(packed))
	if !ok {
		panic(ErrIndexOutOfRange)
	}

	// The lower half is the number of entries. Each one is a bool and an atom.
	entries := make([]JSPropertyEnum, uint32(value))
	for i := range entries {
		data, ok := r.mem.mem.Read(uint32(value>>tagShift)+uint32(i)*jsPropertyEnumSize, jsPropertyEnumSize)
		if !ok {
			panic(ErrIndexOutOfRange)
		}

		entries[i].isEnumerable = data[0] != 0
		entries[i].atom = JSAtom(binary.LittleEndian.Uint32(data[jsPropertyEnumSize/2:]))
	}

	return entries, nil
}
