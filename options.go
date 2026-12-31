package qjs

import (
	"context"
	"crypto/rand"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"

	"github.com/tetratelabs/wazero"
	"github.com/tetratelabs/wazero/sys"
)

const (
	// JsEvalTypeGlobal evaluates code in global scope (default).
	JsEvalTypeGlobal = (0 << 0)
	// JsEvalTypeModule evaluates code as ES6 module.
	JsEvalTypeModule = (1 << 0)
	// JsEvalTypeDirect performs direct call (internal use).
	JsEvalTypeDirect = (2 << 0)
	// JsEvalTypeInDirect performs indirect call (internal use).
	JsEvalTypeInDirect = (3 << 0)
	// JsEvalTypeMask masks the eval type bits.
	JsEvalTypeMask = (3 << 0)
	// JsEvalFlagStrict forces strict mode execution.
	JsEvalFlagStrict = (1 << 3)
	// JsEvalFlagUnUsed is reserved for future use.
	JsEvalFlagUnUsed = (1 << 4)
	// JsEvalFlagCompileOnly returns a JS bytecode/module for JS_EvalFunction().
	JsEvalFlagCompileOnly = (1 << 5)
	// JsEvalFlagBackTraceBarrier prevents the stack frames before this eval in the Error() backtraces.
	JsEvalFlagBackTraceBarrier = (1 << 6)
	// JsEvalFlagAsync enables top-level await (global scope only).
	JsEvalFlagAsync = (1 << 7)
	// JsEvalFlagExports returns all exports of a module. It is not a flag of QuickJS.
	JsEvalFlagExports = (1 << 16)
)

type Option struct {
	// CWD is the host directory that scripts see as "/", for example "." for the
	// current working directory. Scripts can read, change and delete the files in it.
	// Without CWD and FS, scripts have no access to files, and Eval, Load and Compile
	// can not read them either.
	CWD string
	// FS is used instead of CWD when it is set. Scripts can only read from it.
	FS fs.FS
	// DisableFilesystem ignores CWD and FS.
	//
	// Deprecated: Scripts have no access to files unless CWD or FS is set.
	DisableFilesystem bool
	// ModuleLoader returns the source code of a module, so that modules do not have to
	// be files. It is called for each module that is imported for the first time, and
	// for Eval, Load and Compile of a module without Code or Bytecode.
	//
	// A relative name is resolved with the name of the importing module: "./b.js" in
	// "lib/a.js" is "lib/b.js". A name that ends with ".json" must return JSON. When
	// the error is fs.ErrNotExist, the module is loaded from CWD or FS.
	ModuleLoader func(name string) (string, error)
	// ModuleConfig changes the configuration of the WASM module, for example to set the
	// clock, the source of random numbers or environment variables. It receives the
	// configuration that qjs has prepared and returns the one to use. Other goroutines
	// can not use the runtime while a script sleeps if it replaces the nanosleep function.
	// MaxExecutionTime is measured with the nanotime function.
	ModuleConfig      func(config wazero.ModuleConfig) wazero.ModuleConfig
	StartFunctionName string
	Context           context.Context
	// Enabling this option significantly increases evaluation time
	// because every operation must check the done context, which introduces additional overhead.
	CloseOnContextDone bool
	DisableBuildCache  bool
	CacheDir           string
	MemoryLimit        int
	// MaxStackSize is the stack size in bytes that JavaScript can use before a
	// RangeError is thrown. The default is also the maximum, 1 MiB.
	MaxStackSize int
	// MaxExecutionTime is the time limit in milliseconds for each call into the
	// runtime, such as Eval or Invoke. There is no limit by default. Time that is
	// spent in Go functions counts, but these functions are not interrupted.
	MaxExecutionTime int
	GCThreshold      int
	QuickJSWasmBytes []byte
	// ProxyFunction replaces the function that calls the Go functions of scripts, so
	// SetFunc, SetAsyncFunc and ModuleLoader do not work with it.
	//
	// Deprecated: Do not set this option. It will be removed.
	ProxyFunction any
	Stdout        io.Writer
	Stderr        io.Writer
}

// EvalOption configures JavaScript evaluation behavior in QuickJS context.
type EvalOption struct {
	c           *Context
	file        string
	code        string
	hasCode     bool
	bytecode    []byte
	bytecodeLen int
	flags       uint64

	// QuickJS value handles for memory management
	fileValue     *Value
	codeValue     *Value
	byteCodeValue *Value
	optionHandle  *Handle
}

// EvalOptionFunc configures evaluation behavior using functional option pattern.
type EvalOptionFunc func(*EvalOption)

// createEvalOption initializes default option with global scope and strict mode.
func createEvalOption(c *Context, file string, flags ...EvalOptionFunc) *EvalOption {
	evalOption := &EvalOption{
		c: c,
		// QuickJS only knows "/" as a path separator.
		file:  filepath.ToSlash(file),
		flags: JsEvalTypeGlobal | JsEvalFlagStrict,
	}

	for _, flag := range flags {
		flag(evalOption)
	}

	return evalOption
}

// Code sets the JavaScript source code to evaluate.
func Code(code string) EvalOptionFunc {
	return func(o *EvalOption) {
		o.code = code
		o.hasCode = true
	}
}

// Bytecode sets precompiled JavaScript bytecode to execute.
func Bytecode(buf []byte) EvalOptionFunc {
	return func(o *EvalOption) {
		o.bytecode = buf
		o.bytecodeLen = len(buf)
	}
}

// TypeGlobal sets evaluation to run in global scope (default behavior).
func TypeGlobal() EvalOptionFunc {
	return func(o *EvalOption) {
		o.flags |= JsEvalTypeGlobal
	}
}

// TypeModule sets evaluation to run as ES6 module.
func TypeModule() EvalOptionFunc {
	return func(o *EvalOption) {
		o.flags |= JsEvalTypeModule
	}
}

// FlagAsync enables top-level await in global scripts.
// Returns a promise from JS_Eval(). Only valid with TypeGlobal.
func FlagAsync() EvalOptionFunc {
	return func(o *EvalOption) {
		o.flags |= JsEvalFlagAsync
	}
}

// FlagExports evaluates the code as an ES6 module and returns an object with all of
// its exports, instead of only the default export.
func FlagExports() EvalOptionFunc {
	return func(o *EvalOption) {
		o.flags |= JsEvalTypeModule | JsEvalFlagExports
	}
}

// FlagStrict forces strict mode execution.
func FlagStrict() EvalOptionFunc {
	return func(o *EvalOption) {
		o.flags |= JsEvalFlagStrict
	}
}

// FlagCompileOnly compiles code without execution.
// Returns bytecode object for later execution with JS_EvalFunction().
func FlagCompileOnly() EvalOptionFunc {
	return func(o *EvalOption) {
		o.flags |= JsEvalFlagCompileOnly
	}
}

// TypeDirect sets direct call mode (internal QuickJS use).
func TypeDirect() EvalOptionFunc {
	return func(o *EvalOption) {
		o.flags |= JsEvalTypeDirect
	}
}

// TypeIndirect sets indirect call mode (internal QuickJS use).
func TypeIndirect() EvalOptionFunc {
	return func(o *EvalOption) {
		o.flags |= JsEvalTypeInDirect
	}
}

// TypeMask applies eval type mask (internal QuickJS use).
func TypeMask() EvalOptionFunc {
	return func(o *EvalOption) {
		o.flags |= JsEvalTypeMask
	}
}

// FlagUnused is reserved for future QuickJS features.
func FlagUnused() EvalOptionFunc {
	return func(o *EvalOption) {
		o.flags |= JsEvalFlagUnUsed
	}
}

// FlagBacktraceBarrier excludes stack frames before this eval from error backtraces.
func FlagBacktraceBarrier() EvalOptionFunc {
	return func(o *EvalOption) {
		o.flags |= JsEvalFlagBackTraceBarrier
	}
}

// Handle creates QuickJS evaluation option handle for WASM function calls.
func (o *EvalOption) Handle() (handle uint64) {
	codeHandle := uint64(0)
	byteCodeHandle := uint64(0)
	o.fileValue = o.c.NewStringHandle(o.file)

	if o.hasCode {
		o.codeValue = o.c.NewStringHandle(o.code)
		codeHandle = o.codeValue.Raw()
	}

	if o.bytecode != nil {
		o.byteCodeValue = o.c.NewBytes(o.bytecode)
		byteCodeHandle = o.byteCodeValue.Raw()
	}

	// Create QuickJS option struct via WASM call
	o.optionHandle = o.c.runtime.Call(
		"QJS_CreateEvalOption",
		codeHandle,
		uint64(len(o.code)),
		byteCodeHandle,
		uint64(o.bytecodeLen),
		o.fileValue.Raw(),
		o.flags,
	)

	return o.optionHandle.Raw()
}

// Free releases the WASM memory that Handle allocated.
func (o *EvalOption) Free() {
	o.optionHandle.Free()

	for _, value := range []*Value{o.fileValue, o.codeValue, o.byteCodeValue} {
		if value != nil {
			value.handle.Free()
		}
	}
}

// moduleConfig returns the wazero configuration for the QuickJS module.
func (o Option) moduleConfig(sleep sys.Nanosleep) (wazero.ModuleConfig, error) {
	config := wazero.NewModuleConfig().
		WithStartFunctions(o.StartFunctionName).
		WithSysWalltime().
		WithSysNanotime().
		WithRandSource(rand.Reader).
		WithNanosleep(sleep).
		WithStdout(o.Stdout).
		WithStderr(o.Stderr)

	switch {
	case o.FS != nil:
		config = config.WithFSConfig(wazero.NewFSConfig().WithFSMount(o.FS, "/"))
	case o.CWD != "":
		config = config.WithFSConfig(wazero.NewFSConfig().WithDirMount(o.CWD, "/"))
	}

	if o.ModuleConfig != nil {
		if config = o.ModuleConfig(config); config == nil {
			return nil, errNilModuleConfig
		}
	}

	return config, nil
}

// canLoadFiles returns false if it is certain that there are no files.
func (o Option) canLoadFiles() bool {
	return o.CWD != "" || o.FS != nil || o.ModuleConfig != nil
}

func getRuntimeOption(options ...Option) (option Option, err error) {
	if len(options) == 0 {
		option = Option{}
	} else {
		option = options[0]
	}

	if option.DisableFilesystem {
		option.CWD, option.FS = "", nil
	}

	if option.CWD != "" {
		// The directory must stay the same when the process changes its own one.
		if option.CWD, err = filepath.Abs(option.CWD); err != nil {
			return Option{}, fmt.Errorf("cannot get current working directory: %w", err)
		}
	}

	if option.Context == nil {
		option.Context = context.Background()
	}

	if option.Stdout == nil {
		option.Stdout = os.Stdout
	}

	if option.Stderr == nil {
		option.Stderr = os.Stderr
	}

	return option, nil
}
