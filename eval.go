package qjs

import (
	"errors"
	"fmt"
	"io/fs"
	"strings"
	"unsafe"
)

func load(c *Context, file string, flags ...EvalOptionFunc) (value *Value, err error) {
	defer recoverFailure(&value, &err)

	if file == "" {
		return nil, ErrInvalidFileName
	}

	// Module: Force TypeModule() since load only works with modules
	flags = append(flags, TypeModule())

	option := createEvalOption(c, file, flags...)
	if err := option.loadModule(); err != nil {
		return nil, err
	}

	option.useCache()

	return option.run("QJS_Load")
}

func eval(c *Context, file string, flags ...EvalOptionFunc) (value *Value, err error) {
	defer recoverFailure(&value, &err)

	if file == "" {
		return nil, ErrInvalidFileName
	}

	option := createEvalOption(c, file, flags...)
	if err := option.loadModule(); err != nil {
		return nil, err
	}

	option.useCache()

	return option.run("QJS_Eval")
}

// run evaluates the code, or uses a copy of what is known to be the result.
func (o *EvalOption) run(name string) (*Value, error) {
	raw, exception := o.evaluate(name)
	if exception != nil {
		return nil, o.c.explainLoadError(exception.takeException())
	}

	value, err := o.c.checkResult(raw)

	return value, o.c.explainLoadError(err)
}

func (o *EvalOption) evaluate(name string) (raw uint64, exception *Value) {
	r := o.c.runtime

	r.begin()
	defer r.end()

	return o.evaluateOnce(name)
}

// evaluateHeld runs the code. No other goroutine can use the runtime meanwhile, unless the code waits.
func (o *EvalOption) evaluateHeld(name string) (raw uint64, exception *Value) {
	r := o.c.runtime
	file := r.copyHeld(o.file)

	var code, bytecode, sharedID, wantBytecode, copied uint64

	size := o.bytecodeLen

	if o.hasCode && o.shared == nil {
		copied = r.copyHeld(o.code)
		code = copied
	}

	switch {
	case o.shared != nil:
		// The registry keeps the bytecode in memory until QuickJS releases the ID.
		sharedID = r.registry.Register(o.shared)
		bytecode = uint64(uintptr(unsafe.Pointer(&o.shared.bytecode[0])))
		size = len(o.shared.bytecode)
	case len(o.bytecode) != 0:
		bytecode = r.copyHeld(unsafe.String(&o.bytecode[0], len(o.bytecode)))
	case o.unshared != nil:
		wantBytecode = 1
	}

	option := r.exec("QJS_CreateEvalOption", code, uint64(len(o.code)), bytecode, uint64(size), file, o.flags,
		sharedID, wantBytecode)

	if raw = r.exec(name, r.context.handle.raw, option); isExceptionRaw(raw) {
		exception = r.exceptionHeld()
	}

	o.updateCache(option)
	r.exec("QJS_FreeEvalOption", r.context.handle.raw, option)
	r.freeMemoryHeld(file)
	r.freeMemoryHeld(copied)

	if o.shared == nil {
		r.freeMemoryHeld(bytecode)
	}

	return raw, exception
}

func compile(c *Context, file string, flags ...EvalOptionFunc) (_ []byte, err error) {
	defer recoverFailure(nil, &err)

	option := createEvalOption(c, file, flags...)
	if err := option.loadModule(); err != nil {
		return nil, err
	}

	evalOptions := option.Handle()
	defer option.Free()

	// The result is a packed pointer, not a JS value.
	raw, exception := c.runtime.callAndCatch("QJS_Compile2", isNullPtr, c.Raw(), evalOptions)
	if exception != nil {
		defer exception.Free()

		return nil, c.explainLoadError(exception.Exception())
	}

	handle := NewHandle(c.runtime, raw)
	defer handle.Free()

	return handle.Bytes(), nil
}

// loadModule gets the code from the module loader if the options have no code.
func (o *EvalOption) loadModule() error {
	loader := o.c.runtime.option.ModuleLoader
	if loader == nil || o.hasCode || o.bytecode != nil || o.flags&JsEvalTypeMask != JsEvalTypeModule {
		return nil
	}

	code, err := loader(o.file)
	if errors.Is(err, fs.ErrNotExist) {
		return nil
	}

	if err != nil {
		return fmt.Errorf("failed to load module %s: %w", o.file, err)
	}

	Code(code)(o)

	return nil
}

// setModuleLoader lets QuickJS ask Go for the modules that scripts import.
func (c *Context) setModuleLoader(loader func(name string) (string, error)) {
	fn := c.Function(func(this *This) (*Value, error) {
		name := this.Args()[0].String()

		code, err := loader(name)
		if errors.Is(err, fs.ErrNotExist) {
			return nil, nil
		}

		if err != nil {
			return nil, fmt.Errorf("failed to load module %s: %w", name, err)
		}

		return this.context.NewString(code), nil
	})
	defer fn.Free()

	c.Call("QJS_SetModuleLoader", c.Raw(), fn.Raw())
}

// explainLoadError adds the reason when a file can not be loaded because the runtime
// has no access to files.
func (c *Context) explainLoadError(err error) error {
	if err == nil || c.runtime.option.canLoadFiles() {
		return err
	}

	message := err.Error()
	if !strings.Contains(message, "could not load ") && !strings.Contains(message, "No such file or directory") {
		return err
	}

	return fmt.Errorf("%w: %w", ErrNoFileAccess, err)
}
