package qjs

func load(c *Context, file string, flags ...EvalOptionFunc) (value *Value, err error) {
	defer recoverFailure(&value, &err)

	if file == "" {
		return nil, ErrInvalidFileName
	}

	// Module: Force TypeModule() since load only works with modules
	flags = append(flags, TypeModule())
	option := createEvalOption(c, file, flags...)

	evalOptions := option.Handle()
	defer option.Free()

	return c.callJS("QJS_Load", c.Raw(), evalOptions)
}

func eval(c *Context, file string, flags ...EvalOptionFunc) (value *Value, err error) {
	defer recoverFailure(&value, &err)

	if file == "" {
		return nil, ErrInvalidFileName
	}

	option := createEvalOption(c, file, flags...)

	evalOptions := option.Handle()
	defer option.Free()

	return c.callJS("QJS_Eval", c.Raw(), evalOptions)
}

func compile(c *Context, file string, flags ...EvalOptionFunc) (_ []byte, err error) {
	defer recoverFailure(nil, &err)

	option := createEvalOption(c, file, flags...)

	evalOptions := option.Handle()
	defer option.Free()

	// The result is a packed pointer, not a JS value.
	raw, exception := c.runtime.callAndCatch("QJS_Compile2", isNullPtr, c.Raw(), evalOptions)
	if exception != nil {
		defer exception.Free()

		return nil, exception.Exception()
	}

	handle := NewHandle(c.runtime, raw)
	defer handle.Free()

	return handle.Bytes(), nil
}
