package qjs_test

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"testing"
	"testing/fstest"

	"github.com/fastschema/qjs"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
	"github.com/tetratelabs/wazero"
	"github.com/tetratelabs/wazero/sys"
)

// mapLoader returns a module loader for the given modules.
func mapLoader(modules map[string]string) func(string) (string, error) {
	return func(name string) (string, error) {
		if code, ok := modules[name]; ok {
			return code, nil
		}

		return "", fs.ErrNotExist
	}
}

func evalText(t *testing.T, rt *qjs.Runtime, code string, flags ...qjs.EvalOptionFunc) string {
	t.Helper()

	value, err := rt.Eval("test.js", append(flags, qjs.Code(code))...)
	require.NoError(t, err)
	defer value.Free()

	return value.String()
}

func TestFileAccess(t *testing.T) {
	dir := t.TempDir()
	require.NoError(t, os.WriteFile(filepath.Join(dir, "lib.js"), []byte("export default 'from a file'"), 0o600))

	const readFile = "std.loadFile('lib.js')"

	t.Run("off_by_default", func(t *testing.T) {
		chdir(t, dir)

		rt := newTestRuntime(t, qjs.Option{})
		assert.Equal(t, "null", evalText(t, rt, readFile))
		assert.Equal(t, "null", evalText(t, rt, "std.open('new.js', 'w')"))
		assert.NoFileExists(t, filepath.Join(dir, "new.js"))

		_, err := rt.Eval("lib.js", qjs.TypeModule())
		require.ErrorIs(t, err, qjs.ErrNoFileAccess)

		_, err = rt.Load("lib.js")
		require.ErrorIs(t, err, qjs.ErrNoFileAccess)

		_, err = rt.Compile("lib.js", qjs.TypeModule())
		require.ErrorIs(t, err, qjs.ErrNoFileAccess)

		_, err = rt.Eval("main.js", qjs.Code("import v from './lib.js'"), qjs.TypeModule())
		require.ErrorIs(t, err, qjs.ErrNoFileAccess)

		_, err = rt.Eval("main.js", qjs.Code("throw new Error('other')"))
		require.Error(t, err)
		assert.NotErrorIs(t, err, qjs.ErrNoFileAccess)
	})

	t.Run("relative_CWD", func(t *testing.T) {
		chdir(t, dir)

		rt := newTestRuntime(t, qjs.Option{CWD: "."})

		// The directory does not change with the one of the process.
		chdir(t, os.TempDir())
		assert.Equal(t, "export default 'from a file'", evalText(t, rt, readFile))

		_, err := rt.Eval("missing.js", qjs.TypeModule())
		require.Error(t, err)
		assert.NotErrorIs(t, err, qjs.ErrNoFileAccess)
	})

	t.Run("DisableFilesystem", func(t *testing.T) {
		rt := newTestRuntime(t, qjs.Option{CWD: dir, DisableFilesystem: true})
		assert.Equal(t, "null", evalText(t, rt, readFile))
	})
}

func TestFlagExports(t *testing.T) {
	const code = `
		export function double(x) { return x * 2 }
		export const list = [1, 2];
		export default 'main';
	`

	rt := newTestRuntime(t, qjs.Option{})

	check := func(t *testing.T, exports *qjs.Value, err error) {
		t.Helper()
		require.NoError(t, err)
		defer exports.Free()

		result, err := exports.Invoke("double", 21)
		require.NoError(t, err)
		assert.Equal(t, int32(42), result.Int32())
		assert.Equal(t, "main", exports.GetPropertyStr("default").String())
	}

	t.Run("code", func(t *testing.T) {
		exports, err := rt.Eval("a.js", qjs.Code(code), qjs.FlagExports())
		check(t, exports, err)
	})

	t.Run("bytecode", func(t *testing.T) {
		bytecode, err := rt.Compile("b.js", qjs.Code(code), qjs.FlagExports())
		require.NoError(t, err)

		exports, err := rt.Eval("b.js", qjs.Bytecode(bytecode), qjs.FlagExports())
		check(t, exports, err)
	})

	t.Run("to_go", func(t *testing.T) {
		exports, err := rt.Eval("c.js", qjs.Code("export const a = 1; export const b = {c: ['d']}"), qjs.FlagExports())
		require.NoError(t, err)
		defer exports.Free()

		result, err := qjs.ToGoValue[map[string]any](exports)
		require.NoError(t, err)
		assert.Equal(t, map[string]any{"a": int64(1), "b": map[string]any{"c": []any{"d"}}}, result)
	})

	t.Run("top_level_await", func(t *testing.T) {
		exports, err := rt.Eval("d.js", qjs.Code("export const a = await Promise.resolve('later')"), qjs.FlagExports())
		require.NoError(t, err)
		defer exports.Free()
		assert.Equal(t, "later", exports.GetPropertyStr("a").String())
	})

	t.Run("no_exports", func(t *testing.T) {
		exports, err := rt.Eval("e.js", qjs.Code("1"), qjs.FlagExports())
		require.NoError(t, err)
		defer exports.Free()
		assert.True(t, exports.IsObject())
	})

	t.Run("error", func(t *testing.T) {
		_, err := rt.Eval("f.js", qjs.Code("export const a = 1; throw new Error('failed')"), qjs.FlagExports())
		require.ErrorContains(t, err, "failed")
	})
}

func TestModuleLoader(t *testing.T) {
	t.Run("imports", func(t *testing.T) {
		var names []string

		modules := mapLoader(map[string]string{
			"lib/a.js":    "import { b } from './b.js'; import data from '../data.json'; export default b + data.n",
			"lib/b.js":    "export const b = 1",
			"data.json":   `{"n": 41}`,
			"@scope/name": "export default import.meta.url",
			"empty":       "",
		})

		rt := newTestRuntime(t, qjs.Option{ModuleLoader: func(name string) (string, error) {
			names = append(names, name)

			return modules(name)
		}})

		assert.Equal(t, "42", evalText(t, rt, "import a from './lib/a.js'; export default a", qjs.TypeModule()))
		assert.Equal(t, []string{"lib/a.js", "lib/b.js", "data.json"}, names)
		assert.Equal(t, "42", evalText(t, rt, "export default (await import('lib/a.js')).default", qjs.TypeModule()))
		assert.Len(t, names, 3, "a module is loaded once")

		assert.Equal(t, "file://@scope/name",
			evalText(t, rt, "import url from '@scope/name'; import 'empty'; export default url", qjs.TypeModule()))
	})

	t.Run("main_module", func(t *testing.T) {
		rt := newTestRuntime(t, qjs.Option{ModuleLoader: mapLoader(map[string]string{
			"main.js": "import b from './b.js'; export default b; export const c = 'c'",
			"b.js":    "export default 'b'",
		})})

		value, err := rt.Eval("main.js", qjs.TypeModule())
		require.NoError(t, err)
		assert.Equal(t, "b", value.String())
		value.Free()

		bytecode, err := rt.Compile("main.js", qjs.TypeModule())
		require.NoError(t, err)

		value, err = rt.Eval("main2.js", qjs.Bytecode(bytecode), qjs.FlagExports())
		require.NoError(t, err)
		assert.Equal(t, "c", value.GetPropertyStr("c").String())
		value.Free()
	})

	t.Run("falls_back_to_files", func(t *testing.T) {
		rt := newTestRuntime(t, qjs.Option{
			FS:           fstest.MapFS{"file.js": {Data: []byte("export default 'file'")}},
			ModuleLoader: mapLoader(map[string]string{"code.js": "export default 'code'"}),
		})

		assert.Equal(t, "file,code", evalText(t, rt,
			"import a from 'file.js'; import b from 'code.js'; export default [a, b].join()", qjs.TypeModule()))

		value, err := rt.Eval("file.js", qjs.TypeModule())
		require.NoError(t, err)
		assert.Equal(t, "file", value.String())
		value.Free()
	})

	t.Run("errors", func(t *testing.T) {
		errDenied := errors.New("access denied")

		rt := newTestRuntime(t, qjs.Option{ModuleLoader: func(name string) (string, error) {
			switch name {
			case "denied":
				return "", errDenied
			case "panic":
				panic("loader failed")
			case "syntax":
				return "export const = 1", nil
			case "bad.json":
				return "{", nil
			default:
				return "", fmt.Errorf("%s: %w", name, fs.ErrNotExist)
			}
		}})

		for name, message := range map[string]string{
			"denied": "access denied", "panic": "loader failed", "syntax": "SyntaxError",
			"bad.json": "SyntaxError", "missing": "could not load module",
		} {
			_, err := rt.Eval("main.js", qjs.Code("import '"+name+"'"), qjs.TypeModule())
			require.ErrorContains(t, err, message, name)
			assert.Equal(t, name == "denied", errors.Is(err, errDenied), name)

			_, err = rt.Eval("main.js", qjs.Code("await import('"+name+"')"), qjs.TypeModule())
			require.ErrorContains(t, err, message, name)
		}

		_, err := rt.Eval("denied", qjs.TypeModule())
		require.ErrorIs(t, err, errDenied)
		assert.Equal(t, "2", evalText(t, rt, "1 + 1"), "the runtime can be used after an error")
	})

	t.Run("uses_the_runtime", func(t *testing.T) {
		var rt *qjs.Runtime

		rt = newTestRuntime(t, qjs.Option{ModuleLoader: func(name string) (string, error) {
			value, err := rt.Eval("name.js", qjs.Code("'"+name+"'.toUpperCase()"))
			if err != nil {
				return "", err
			}
			defer value.Free()

			return "export default '" + value.String() + "'", nil
		}})

		assert.Equal(t, "ABC", evalText(t, rt, "import a from 'abc'; export default a", qjs.TypeModule()))
	})
}

func TestModuleConfig(t *testing.T) {
	t.Run("clock_env_and_files", func(t *testing.T) {
		var stdout bytes.Buffer

		rt := newTestRuntime(t, qjs.Option{ModuleConfig: func(config wazero.ModuleConfig) wazero.ModuleConfig {
			return config.
				WithEnv("NAME", "value").
				WithStdout(&stdout).
				WithFSConfig(wazero.NewFSConfig().WithFSMount(fstest.MapFS{"a.txt": {Data: []byte("text")}}, "/")).
				WithWalltime(func() (int64, int32) { return 86400, 0 }, sys.ClockResolution(1))
		}})

		assert.Equal(t, "1970-01-02T00:00:00.000Z", evalText(t, rt, "new Date().toISOString()"))
		assert.Equal(t, "value", evalText(t, rt, "std.getenv('NAME')"))
		assert.Equal(t, "text", evalText(t, rt, "std.loadFile('a.txt')"))
		evalText(t, rt, "console.log('hello')")
		assert.Equal(t, "hello\n", stdout.String())
	})

	t.Run("nil", func(t *testing.T) {
		_, err := qjs.New(qjs.Option{ModuleConfig: func(wazero.ModuleConfig) wazero.ModuleConfig { return nil }})
		require.ErrorContains(t, err, "ModuleConfig returned nil")
	})
}

type codeError struct{ code int }

func (e *codeError) Error() string { return fmt.Sprintf("code %d", e.code) }

func TestGoErrorsKeepTheirCause(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	ctx := rt.Context()
	cause := fmt.Errorf("not found: %w", &codeError{404})

	ctx.SetFunc("fail", func(*qjs.This) (*qjs.Value, error) { return nil, cause })
	ctx.SetFunc("panics", func(*qjs.This) (*qjs.Value, error) { panic(cause) })
	ctx.SetAsyncFunc("failLater", func(this *qjs.This) {
		reason := this.Context().NewError(cause)
		defer reason.Free()

		_ = this.Promise().Reject(reason)
	})

	converted, err := qjs.ToJsValue(ctx, func() (int, error) { return 0, cause })
	require.NoError(t, err)
	ctx.Global().SetPropertyStr("converted", converted)

	assertCause := func(t *testing.T, err error) {
		t.Helper()

		var target *codeError

		require.ErrorIs(t, err, cause)
		require.ErrorAs(t, err, &target)
		assert.Equal(t, 404, target.code)
		assert.Contains(t, err.Error(), "not found: code 404")
	}

	for _, code := range []string{
		"fail()", "panics()", "converted()",
		"try { fail() } catch (e) { throw e }",
		"try { fail() } catch (e) { e.message = 'other: ' + e.message; throw e }",
	} {
		_, err := ctx.Eval("a.js", qjs.Code(code))
		assertCause(t, err)
		assert.Contains(t, err.Error(), "a.js", "the error has the stack of the script")
	}

	_, err = ctx.Eval("b.js", qjs.Code("await failLater()"), qjs.TypeModule())
	assertCause(t, err)

	fn, err := ctx.Eval("c.js", qjs.Code("() => fail()"))
	require.NoError(t, err)
	defer fn.Free()

	_, err = ctx.Invoke(fn, ctx.Global())
	assertCause(t, err)

	// The error can also be a value.
	value, err := ctx.Eval("d.js", qjs.Code("(() => { try { fail() } catch (error) { return {error} } })()"))
	require.NoError(t, err)
	defer value.Free()

	result, err := qjs.ToGoValue[map[string]error](value)
	require.NoError(t, err)
	assert.Same(t, cause, result["error"])

	// Scripts do not see the reference, and other errors have no Go error.
	assert.Equal(t, "message", evalText(t, rt,
		"try { fail() } catch (e) { Object.keys(e).concat(Object.keys({...e})).filter((k, i, a) => a.indexOf(k) == i).join() }"))

	_, err = ctx.Eval("e.js", qjs.Code("try { fail() } catch (e) { throw new Error(e.message) }"))
	require.ErrorContains(t, err, "not found")
	assert.NotErrorIs(t, err, cause)
	assert.NotErrorIs(t, err, context.Canceled)

	before := rt.RegistryLen()
	for range 50 {
		_, err = ctx.Eval("f.js", qjs.Code("try { fail() } catch (e) {}"))
		require.NoError(t, err)
	}
	assert.LessOrEqual(t, rt.RegistryLen(), before+1, "the errors are released")
}

// chdir changes the working directory until the end of the test.
func chdir(t *testing.T, dir string) {
	t.Helper()

	before, err := os.Getwd()
	require.NoError(t, err)
	require.NoError(t, os.Chdir(dir))
	t.Cleanup(func() { _ = os.Chdir(before) })
}
