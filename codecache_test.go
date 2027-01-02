package qjs_test

import (
	"bytes"
	"fmt"
	"strings"
	"sync"
	"testing"

	"github.com/fastschema/qjs"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// sharedLibrary has most kinds of functions. Each of them is called by a part of the result.
const sharedLibrary = `
	const secret = 40;
	let calls = 0;
	const unused = function neverCalled(a, b) { return a + b + secret; };
	function count() { return ++calls; }
	const arrow = (a, { b = 2 } = {}, ...rest) => a + b + rest.length;
	function* numbers(n) { for (let i = 0; i < n; i++) yield () => i; }
	class Animal {
		#name;
		static kind = "animal";
		constructor(name) { this.#name = name; }
		get name() { return this.#name; }
		speak() { return this.name + " speaks"; }
	}
	class Dog extends Animal {
		speak() { return super.speak() + " " + new.target; }
	}
	function tag(strings, ...values) { return strings.raw.join("|") + values; }
	function template() { return tag` + "`a${1}\\n${2}`" + `; }
	function outer() { const inner = () => { const deep = () => secret + 2n.toString().length; return deep; }; return inner; }
	function evaluates(x) { return (() => eval("x + secret"))(); }
	function fails() {
		null.x;
	}
	function finallyReturns() { try { return "try"; } finally { count(); } }
`

const sharedResult = `JSON.stringify([
	unused.toString(), unused.length, unused.name, unused.lineNumber, unused.fileName,
	count(), count(), arrow(1), arrow(1, { b: 5 }, 0, 0), [...numbers(3)].map(f => f()),
	new Dog("Rex").speak(), Animal.kind, Dog.name, template(), outer()()(), evaluates(2), finallyReturns(), calls,
	(() => { try { fails() } catch (error) { return [error.message, error.stack] } })(),
	Object.getOwnPropertyDescriptor(Animal.prototype, "name").get.toString(),
])`

func TestSharedCodeGivesSameResults(t *testing.T) {
	code := sharedLibrary + sharedResult

	run := func(options ...qjs.EvalOptionFunc) string {
		rt := newTestRuntime(t, qjs.Option{})

		value, err := rt.Eval("library.js", options...)
		require.NoError(t, err)
		defer value.Free()

		return value.String()
	}

	want := run(qjs.Code(code))
	assert.Contains(t, want, "function neverCalled(a, b)")
	assert.Contains(t, want, "Rex speaks")
	assert.Contains(t, want, "library.js:23")
	assert.False(t, qjs.IsSharedSource("library.js", code), "code that runs once is not kept")

	for range 3 {
		assert.Equal(t, want, run(qjs.Code(code)))
		assert.True(t, qjs.IsSharedSource("library.js", code))
	}

	bytecode, err := newTestRuntime(t, qjs.Option{}).Compile("library.js", qjs.Code(code))
	require.NoError(t, err)
	assert.False(t, qjs.IsShared(bytecode))

	for range 3 {
		assert.Equal(t, want, run(qjs.Bytecode(bytecode)))
		assert.True(t, qjs.IsShared(bytecode))
	}

	// The same runtime can also use it more than once.
	rt := newTestRuntime(t, qjs.Option{})

	for i := range 5 {
		value, err := rt.Eval("again.js", qjs.Code(`(() => { const f = () => 6 * 7; return f() })()`))
		require.NoError(t, err, i)
		assert.Equal(t, int32(42), value.Int32())
		value.Free()
	}
}

func TestSharedCodeDependsOnFileAndFlags(t *testing.T) {
	const code = `(function () { return [new Error("x").stack, this === undefined] })().join()`

	for range 3 {
		rt := newTestRuntime(t, qjs.Option{})

		for _, file := range []string{"one.js", "two.js"} {
			value, err := rt.Eval(file, qjs.Code(code))
			require.NoError(t, err)
			assert.Contains(t, value.String(), file)
			assert.Contains(t, value.String(), ",true")
			value.Free()
		}

		_, err := rt.Eval("broken.js", qjs.Code("const x = ;"))
		require.ErrorContains(t, err, "broken.js:1")

		_, err = rt.Eval("throws.js", qjs.Code("throw new Error('from ' + (() => 'script')())"))
		require.ErrorContains(t, err, "from script")
	}
}

func TestSharedModules(t *testing.T) {
	const code = `import { twice } from "lib"; export const four = (() => twice(2))(); export default () => four + 1;`

	loader := func(string) (string, error) { return "export function twice(x) { return x * 2 }", nil }

	for range 3 {
		rt := newTestRuntime(t, qjs.Option{ModuleLoader: loader})

		exports, err := rt.Eval("module.js", qjs.Code(code), qjs.TypeModule(), qjs.FlagExports())
		require.NoError(t, err)

		result, err := exports.InvokeJS("default")
		require.NoError(t, err)
		assert.Equal(t, int32(5), result.Int32())
		result.Free()
		exports.Free()
	}
}

func TestSharedCodeKeepsItsBytes(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})

	bytecode, err := rt.Compile("bytes.js", qjs.Code(`globalThis.late = () => "it is " + ["not", "late"].join(" ")`))
	require.NoError(t, err)

	original := bytes.Clone(bytecode)

	for range 2 {
		value, err := rt.Eval("bytes.js", qjs.Bytecode(bytecode))
		require.NoError(t, err)
		value.Free()
	}

	// The application can use its slice for something else before the first call of the function.
	clear(bytecode)
	assert.True(t, qjs.IsShared(original))

	late, err := rt.Eval("late.js", qjs.Code("late()"))
	require.NoError(t, err)
	assert.Equal(t, "it is not late", late.String())
	late.Free()

	_, err = rt.Eval("bytes.js", qjs.Bytecode(bytecode))
	require.Error(t, err)
	assert.False(t, qjs.IsShared(bytecode))

	damaged := original[:len(original)-3]
	for range 2 {
		_, err = rt.Eval("bytes.js", qjs.Bytecode(damaged))
		require.Error(t, err)
	}
}

func TestSharedCodeIsReleased(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})

	bytecode, err := rt.Compile("released.js", qjs.Code(`globalThis.kept = function () { return 5 }; 1`))
	require.NoError(t, err)

	before := rt.RegistryLen()

	for range 5 {
		value, err := rt.Eval("released.js", qjs.Bytecode(bytecode))
		require.NoError(t, err)
		value.Free()
	}

	assert.LessOrEqual(t, rt.RegistryLen(), before+1, "only the last function needs the bytecode")

	value, err := rt.Eval("delete.js", qjs.Code("kept() + delete globalThis.kept"))
	require.NoError(t, err)
	value.Free()
	assert.Equal(t, before, rt.RegistryLen())
}

// The body of a function can need more memory than there is.
func TestSharedFunctionsNeedMemory(t *testing.T) {
	list := strings.Repeat(`"text",`, 30000)
	code := fmt.Sprintf(`globalThis.large = () => [%s].length; globalThis.small = () => 7; 1`, list)

	bytecode, err := newTestRuntime(t, qjs.Option{}).Compile("large.js", qjs.Code(code))
	require.NoError(t, err)

	value, err := newTestRuntime(t, qjs.Option{}).Eval("large.js", qjs.Bytecode(bytecode))
	require.NoError(t, err)
	value.Free()

	limited := newTestRuntime(t, qjs.Option{MemoryLimit: 1 << 20})

	value, err = limited.Eval("large.js", qjs.Bytecode(bytecode))
	require.NoError(t, err)
	value.Free()

	for range 3 {
		_, err = limited.Eval("call.js", qjs.Code("large()"))
		require.ErrorContains(t, err, "out of memory")
		assert.Equal(t, int32(7), evalInt(t, limited, "small()"))
	}
}

func TestSharedCodeInManyRuntimes(t *testing.T) {
	var group sync.WaitGroup

	for worker := range 8 {
		group.Add(1)

		go func() {
			defer group.Done()

			for i := range 20 {
				rt, err := qjs.New()
				if !assert.NoError(t, err) {
					return
				}

				code := fmt.Sprintf(`(() => { const add = (a, b) => a + b; return [1, 2, 3].reduce(add) + %d })()`, i%5)

				value, err := rt.Eval("many.js", qjs.Code(code))
				if assert.NoError(t, err, worker) {
					assert.Equal(t, int32(6+i%5), value.Int32())
					value.Free()
				}

				rt.Close()
			}
		}()
	}

	group.Wait()
}

func TestCodeCacheIsLimited(t *testing.T) {
	const megabyte = 1 << 20

	kept, size := qjs.CacheSizes(17*megabyte, 16*megabyte, 15*megabyte, 14*megabyte, 13*megabyte, 12*megabyte)
	assert.Equal(t, []bool{false, false, true, true, true, true}, kept)
	assert.Equal(t, 54*megabyte, size)
}

func TestCompiledAsyncCode(t *testing.T) {
	for range 3 {
		rt := newTestRuntime(t, qjs.Option{})

		bytecode, err := rt.Compile("async.js", qjs.Code("await Promise.resolve(5)"), qjs.FlagAsync())
		require.NoError(t, err)

		value, err := rt.Eval("async.js", qjs.Bytecode(bytecode), qjs.FlagAsync())
		require.NoError(t, err)
		assert.Equal(t, int32(5), value.Int32())
		value.Free()
	}
}
