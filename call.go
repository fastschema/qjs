package qjs

import (
	"encoding/binary"
	"fmt"
	"slices"

	"github.com/tetratelabs/wazero/api"
)

// create calls a WASM function that creates a value. When the runtime is closed or
// not usable, the value is undefined. Goroutines that finish late can then still
// create a value for Promise().Resolve, which returns an error.
func (c *Context) create(fn func() uint64) *Value {
	return c.orUndefined(func() *Value { return c.NewValue(NewHandle(c.runtime, fn())) })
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

// callJS calls a WASM function that returns a JavaScript value, and turns an
// exception into an error.
func (c *Context) callJS(name string, args ...uint64) (*Value, error) {
	raw, exception := c.runtime.callAndCatch(name, isExceptionRaw, args...)
	if exception != nil {
		defer exception.Free()

		return nil, exception.Exception()
	}

	value := c.NewValue(NewHandle(c.runtime, raw))
	if value.IsError() {
		defer value.Free()

		return nil, value.Exception()
	}

	return value, nil
}

// stringOf calls a WASM function that returns the string for a value or an atom.
func (c *Context) stringOf(name string, raw uint64) string {
	text, exception := c.runtime.callString(name, c.Raw(), raw)
	if exception != nil {
		exception.Free()
	}

	return text
}

func isExceptionRaw(raw uint64) bool { return raw == rawException }

func isNullPtr(raw uint64) bool { return uint32(raw) == NullPtr }

func (c *Context) newFunction(fn *goFunction, isAsync uint64) *Value {
	// The JavaScript function owns the ID.
	fnID := c.runtime.registry.Register(fn)

	return c.Call("QJS_CreateFunctionProxy", c.Raw(), fnID, c.registryID, isAsync)
}

func (r *Runtime) call(name string, args ...uint64) uint64 {
	r.begin()
	defer r.end()

	return r.exec(name, args...)
}

// callAndCatch calls a WASM function. If failed returns true for the result, it also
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

// callWithString calls a WASM function that takes a string at position pos of its
// arguments, followed by the length of the string.
func (r *Runtime) callWithString(name string, pos int, data string, args ...uint64) uint64 {
	r.begin()
	defer r.end()

	ptr := r.copyHeld(data)
	result := r.exec(name, slices.Insert(args, pos, ptr, uint64(len(data)))...)
	r.freeMemoryHeld(ptr)

	return result
}

// callString calls a WASM function that returns a packed string, and frees it. When
// the function returned NULL, callString returns the exception.
func (r *Runtime) callString(name string, args ...uint64) (string, *Value) {
	r.begin()
	defer r.end()

	packed := r.exec(name, args...)
	if packed == 0 {
		return "", r.exceptionHeld()
	}

	text := string(r.unpackHeld(packed))
	r.freeMemoryHeld(packed)

	return text, nil
}

// exec calls a WASM function between begin and end.
func (r *Runtime) exec(name string, args ...uint64) uint64 {
	for len(r.functions) < r.gate.level {
		r.functions = append(r.functions, map[string]api.Function{})
	}

	// wazero allocates a stack for each function that it exports, so keep them.
	functions := r.functions[r.gate.level-1]

	fn := functions[name]
	if fn == nil {
		if fn = r.instance.module.ExportedFunction(name); fn == nil {
			panic(fmt.Errorf("WASM function %s not found", name))
		}

		functions[name] = fn
	}

	results, err := fn.Call(r.option.Context, args...)
	if err != nil {
		panic(r.fail("failed to call "+name, err))
	}

	if len(results) == 0 {
		return 0
	}

	return results[0]
}

func (r *Runtime) mallocHeld(size uint64) uint64 {
	ptrs, err := r.malloc.Call(r.option.Context, size)
	if err != nil {
		panic(r.fail("failed to allocate memory", err))
	}

	return ptrs[0]
}

func (r *Runtime) freeMemoryHeld(ptr uint64) {
	if ptr == 0 {
		return
	}

	if _, err := r.free.Call(r.option.Context, ptr); err != nil {
		panic(r.fail("failed to free memory", err))
	}
}

// copyHeld copies the data and a null terminator to new WASM memory.
func (r *Runtime) copyHeld(data string) uint64 {
	ptr := r.mallocHeld(uint64(len(data)) + 1)
	if ptr == 0 {
		panic(fmt.Errorf("failed to allocate %d bytes of WASM memory", len(data)+1))
	}

	memory := r.mem.mem
	if !memory.WriteString(uint32(ptr), data) || !memory.WriteByte(uint32(ptr)+uint32(len(data)), StringTerminator) {
		panic(ErrIndexOutOfRange)
	}

	return ptr
}

// unpackHeld returns the data of a packed pointer. It is only valid until the next
// call into the WASM module.
func (r *Runtime) unpackHeld(packed uint64) []byte {
	value, ok := r.mem.mem.ReadUint64Le(uint32(packed))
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

// callEntries calls a WASM function that returns a packed list of properties. When
// the function returned NULL, callEntries returns the exception.
func (r *Runtime) callEntries(name string, args ...uint64) ([]JSPropertyEnum, *Value) {
	r.begin()
	defer r.end()

	packed := r.exec(name, args...)
	if packed == 0 {
		return nil, r.exceptionHeld()
	}
	defer r.freeMemoryHeld(packed)

	value, ok := r.mem.mem.ReadUint64Le(uint32(packed))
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
