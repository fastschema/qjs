package qjs_test

import (
	"context"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/fastschema/qjs"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func newTestRuntime(t *testing.T, option qjs.Option) *qjs.Runtime {
	t.Helper()

	rt, err := qjs.New(option)
	require.NoError(t, err)
	t.Cleanup(rt.Close)

	return rt
}

func evalInt(t *testing.T, rt *qjs.Runtime, code string) int32 {
	t.Helper()

	val, err := rt.Eval("test.js", qjs.Code(code))
	require.NoError(t, err)
	defer val.Free()

	return val.Int32()
}

// The string was read after it had been freed. (#44)
func TestJSONStringifyReturnsIntactData(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})

	for i := range 300 {
		want := map[string]any{"id": float64(i), "name": strings.Repeat("approved ✓✓", i%60)}
		val, err := rt.Eval("test.js", qjs.Code(fmt.Sprintf(`({ id: %d, name: "approved ✓✓".repeat(%d) })`, i, i%60)))
		require.NoError(t, err)

		str, err := val.JSONStringify()
		val.Free()
		require.NoError(t, err)

		var got map[string]any
		require.NoError(t, json.Unmarshal([]byte(str), &got), str)
		require.Equal(t, want, got)
	}
}

// Deep recursion must be a JavaScript error, not a crash. (#43, #47)
func TestStackOverflowIsCatchable(t *testing.T) {
	nested := func(depth int) string {
		return strings.Repeat("(", depth) + "1" + strings.Repeat(")", depth)
	}

	for _, size := range []int{0, 256 << 10, 1 << 30} {
		t.Run(fmt.Sprintf("MaxStackSize_%d", size), func(t *testing.T) {
			rt := newTestRuntime(t, qjs.Option{MaxStackSize: size, MemoryLimit: 256 << 20})
			assert.Equal(t, int32(1), evalInt(t, rt, nested(1000)))

			for _, code := range []string{
				"(function f() { return f() + 1 })()",
				nested(1_000_000),
				"let a = []; for (let i = 0; i < 1e6; i++) a = [a]; JSON.stringify(a)",
			} {
				_, err := rt.Eval("test.js", qjs.Code(code))
				require.ErrorContains(t, err, "Maximum call stack size exceeded")
				assert.True(t, rt.IsUsable())
			}

			assert.Equal(t, int32(7), evalInt(t, rt, `
				function f() { return f() + 1 }
				let r = 0; try { f() } catch (e) { r = e instanceof RangeError ? 7 : 1 } r`))
		})
	}
}

// (#27)
func TestMaxExecutionTime(t *testing.T) {
	const limit = 200 // milliseconds

	assertInterrupted := func(t *testing.T, start time.Time, err error) {
		t.Helper()
		require.ErrorContains(t, err, "interrupted")
		// The clocks of Go and scripts can have a different resolution.
		assert.Greater(t, time.Since(start), limit*time.Millisecond*8/10)
		assert.Less(t, time.Since(start), 10*time.Second)
	}

	for name, code := range map[string]string{
		"loop":            "while (true) {}",
		"loop_with_catch": "while (true) { try { while (true) {} } catch {} }",
		"timer":           "setTimeout(() => {}, 1e8); 1",
		"pending_promise": "new Promise(() => {})",
		"microtasks":      "(async () => { while (true) await 1 })()",
	} {
		t.Run(name, func(t *testing.T) {
			rt := newTestRuntime(t, qjs.Option{MaxExecutionTime: limit})
			start := time.Now()
			_, err := rt.Eval("test.js", qjs.Code(code))
			assertInterrupted(t, start, err)
			assert.True(t, rt.IsUsable())
		})
	}

	t.Run("applies_to_each_call", func(t *testing.T) {
		rt := newTestRuntime(t, qjs.Option{MaxExecutionTime: limit})
		for range 2 {
			start := time.Now()
			_, err := rt.Eval("test.js", qjs.Code("while (true) {}"))
			assertInterrupted(t, start, err)
			time.Sleep(limit * time.Millisecond)
			assert.Equal(t, int32(2), evalInt(t, rt, "for (let i = 0; i < 1e5; i++); 1 + 1"))
		}

		obj, err := rt.Eval("test.js", qjs.Code("({ run() { while (true) {} } })"))
		require.NoError(t, err)
		defer obj.Free()

		start := time.Now()
		_, err = obj.Invoke("run")
		assertInterrupted(t, start, err)
	})

	t.Run("nested_calls_share_the_limit", func(t *testing.T) {
		rt := newTestRuntime(t, qjs.Option{MaxExecutionTime: limit})
		rt.Context().SetFunc("goFunc", func(this *qjs.This) (*qjs.Value, error) {
			return this.Context().NewInt32(1), nil
		})

		start := time.Now()
		_, err := rt.Eval("test.js", qjs.Code("while (true) goFunc()"))
		assertInterrupted(t, start, err)
	})
}

func TestCloseOnContextDone(t *testing.T) {
	// The option must not depend on the options of earlier runtimes.
	newTestRuntime(t, qjs.Option{})

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	rt := newTestRuntime(t, qjs.Option{Context: ctx, CloseOnContextDone: true})
	val := rt.Context().NewString("value")

	time.AfterFunc(100*time.Millisecond, cancel)

	_, err := rt.Eval("test.js", qjs.Code("while (true) {}"))
	require.ErrorIs(t, err, qjs.ErrRuntimeUnusable)
	require.ErrorIs(t, err, context.Canceled)
	assert.False(t, rt.IsUsable())

	_, err = rt.Eval("test.js", qjs.Code("1"))
	require.ErrorIs(t, err, qjs.ErrRuntimeUnusable)
	assert.NotPanics(t, func() {
		val.Free()
		rt.Close()
		rt.Close()
	})
}

func TestPoolDropsUnusableRuntime(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	pool := qjs.NewPool(1, qjs.Option{Context: ctx, CloseOnContextDone: true})
	rt, err := pool.Get()
	require.NoError(t, err)
	cancel()

	_, err = rt.Eval("test.js", qjs.Code("1"))
	require.ErrorIs(t, err, qjs.ErrRuntimeUnusable)
	assert.NotPanics(t, func() { pool.Put(rt) })

	_, err = pool.Get()
	assert.Error(t, err, "the unusable runtime must not be in the pool")
}

// (#39)
func TestAwaitConsumesPromise(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	rt.Context().SetAsyncFunc("asyncFunc", func(this *qjs.This) {
		_ = this.Promise().Resolve(this.Context().NewString("result"))
	})

	for range 100 {
		obj, err := rt.Eval("test.js", qjs.Code("({ promise: asyncFunc() })"))
		require.NoError(t, err)

		promise := obj.GetPropertyStr("promise")
		val, err := promise.Await()
		require.NoError(t, err)
		assert.Equal(t, "result", val.String())

		promise.Free()
		val.Free()
		obj.Free()
	}
}

func TestToByteArrayKeepsArrayBuffer(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	buf, err := rt.Eval("test.js", qjs.Code("globalThis.buf = new Uint8Array(64).fill(7).buffer; buf"))
	require.NoError(t, err)

	want := []byte(strings.Repeat("\x07", 64))

	for range 20 {
		require.Equal(t, want, buf.ToByteArray())
		assert.Equal(t, int32(64*7), evalInt(t, rt, "'x'.repeat(64); new Uint8Array(buf).reduce((a, b) => a + b)"))
	}

	buf.Free()
}

func TestMemoryDoesNotGrow(t *testing.T) {
	text := strings.Repeat("x", 4096)

	for name, run := range map[string]func(*testing.T, *qjs.Runtime, int){
		"NewString": func(_ *testing.T, rt *qjs.Runtime, _ int) { rt.Context().NewString(text).Free() },
		"Eval":      func(t *testing.T, rt *qjs.Runtime, _ int) { evalInt(t, rt, "/*"+text+"*/1") },
		"String": func(t *testing.T, rt *qjs.Runtime, i int) {
			val, err := rt.Eval("test.js", qjs.Code(fmt.Sprintf("'%d'.padEnd(4096, 'é')", i)))
			require.NoError(t, err)
			_ = val.String()
			val.Free()
		},
		"Compile": func(t *testing.T, rt *qjs.Runtime, _ int) {
			_, err := rt.Compile("test.js", qjs.Code("const text = '"+text+"'"))
			require.NoError(t, err)
		},
		"Properties": func(t *testing.T, rt *qjs.Runtime, i int) {
			val, err := rt.Eval("test.js", qjs.Code("({})"))
			require.NoError(t, err)
			name := fmt.Sprintf("%d%s", i, text)
			val.SetPropertyStr(name, rt.Context().NewInt32(1))
			names, err := val.GetOwnPropertyNames()
			require.NoError(t, err)
			require.Equal(t, []string{name}, names)
			val.Free()
		},
	} {
		t.Run(name, func(t *testing.T) {
			rt := newTestRuntime(t, qjs.Option{})
			for i := range 300 {
				run(t, rt, i)
			}

			before := rt.Mem().Size()
			for i := range 1000 {
				run(t, rt, 300+i)
			}

			assert.Less(t, rt.Mem().Size()-before, uint32(1<<20))
		})
	}
}

// A program that builds something big makes no garbage, and the collector waits longer. Garbage that
// comes after that must still go away.
func TestGarbageAfterBigTree(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	evalInt(t, rt, `globalThis.tree = [];
		for (let i = 0; i < 60000; i++) tree.push({ i, next: tree[i - 1], list: [i] });
		tree.length`)
	before := rt.Mem().Size()

	for range 5 {
		assert.Equal(t, int32(100000), evalInt(t, rt, `{
			let n = 0;
			for (let i = 0; i < 100000; i++) { const a = { i }, b = { a }; a.b = b; n += b.a === a }
			n }`))
	}

	assert.Less(t, rt.Mem().Size(), 3*before)
	assert.Equal(t, int32(60000), evalInt(t, rt, "tree.filter((x, i) => x.i === i && x.list[0] === i).length"))
}

func TestDisableFilesystem(t *testing.T) {
	dir := t.TempDir()
	file := filepath.Join(dir, "file.txt")
	require.NoError(t, os.WriteFile(file, []byte("content"), 0o600))

	const read = "std.loadFile('/file.txt') === 'content' ? 1 : 0"
	const write = "const f = std.open('/new.txt', 'w'); if (f) f.close(); f ? 1 : 0"

	rt := newTestRuntime(t, qjs.Option{CWD: dir})
	assert.Equal(t, int32(1), evalInt(t, rt, read))

	rt = newTestRuntime(t, qjs.Option{CWD: dir, DisableFilesystem: true})
	assert.Equal(t, int32(0), evalInt(t, rt, read))
	assert.Equal(t, int32(0), evalInt(t, rt, write))
	assert.NoFileExists(t, filepath.Join(dir, "new.txt"))

	_, err := rt.Eval("test.js", qjs.TypeModule(), qjs.Code("import '/file.js'"))
	assert.Error(t, err)
}

func TestProxyRegistryIDs(t *testing.T) {
	registry := qjs.NewProxyRegistry()
	first, second := registry.Register(1), registry.Register(1)
	assert.NotEqual(t, first+1, second)
	assert.LessOrEqual(t, max(first, second), uint64(1<<53-1))
}

// Each iteration of for (let ...) has its own variables, also after continue.
func TestContinueKeepsIterationsApart(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	scripts := map[string]string{
		"for (let k = 0; k < 4; k++) { fs.push(() => k); if (k === 2) continue }":                         "0,1,2,3",
		"for (let k = 0; k < 4;) { k++; fs.push(() => k); continue }":                                     "1,2,3,4",
		"a: for (let k = 0; k < 3; k++) { for (const z of [1, 2]) { fs.push(() => k + z); continue a } }": "1,2,3",
		"a: b: for (let k = 0; k < 3; k++) { for (;;) { fs.push(() => k); continue a } }":                 "0,1,2",
		"for (let k = 0; k < 3; k++) { try { fs.push(() => k); continue } finally { k += 0 } }":           "0,1,2",
	}
	for script, want := range scripts {
		assert.Equal(t, want, evalText(t, rt, "{ const fs = []; "+script+" fs.map(f => f()).join() }"), script)
	}

	_, err := rt.Context().Eval("label.js", qjs.Code("a: b: { for (;;) { continue a } }"))
	assert.ErrorContains(t, err, "label")
}

// A global variable that becomes read-only keeps its value, also for code that wrote to it often before.
func TestReadOnlyGlobalIsNotWritten(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	assert.Equal(t, "7", evalText(t, rt, `
		var count = 0;
		function set(v) { try { count = v } catch {} }
		for (let i = 0; i < 200000; i++) set(i);
		Object.defineProperty(globalThis, "count", { value: 7, writable: false });
		for (let i = 0; i < 200000; i++) set(i);
		String(count)`))
}

// Functions and enum-like objects that hot code reads can still be written in every way.
func TestWrittenConstants(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	for _, write := range []string{
		"Kind.A = 5", "Kind = { A: 5 }", "globalThis.Kind = { A: 5 }", "Kind['A'] = 5", "Reflect.set(Kind, 'A', 5)",
		"Object.assign(Kind, { A: 5 })", "Object.defineProperty(Kind, 'A', { value: 5 })",
		"Object.defineProperty(Kind, 'A', { get() { return 5 } })", "delete Kind.A; Object.setPrototypeOf(Kind, { A: 5 })",
		"(0, eval)('var Kind = { A: 5 }')", "add = (x) => x + 5",
	} {
		assert.Equal(t, "200000 1000000", evalText(t, rt, `
			var Kind = { A: 1, B: "b" };
			var add = (x) => x + Kind.A;
			function sum() { let s = 0; for (let i = 0; i < 200000; i++) s = add(s); return s }
			var first = sum();
			`+write+`;
			first + " " + sum()`), write)
	}
}

// Programs show these messages to their users.
func TestErrorMessages(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})

	for code, want := range map[string]string{
		`JSON.parse("{x")`:                         "Expected property name or '}' in JSON at position 1 (line 1 column 2)",
		`JSON.parse("[1,2")`:                       "Expected ',' or ']' after array element in JSON at position 4 (line 1 column 5)",
		`JSON.parse('{"a" 1}')`:                    "Expected ':' after property name in JSON at position 5 (line 1 column 6)",
		`JSON.parse('{"a":1 "b":2}')`:              "Expected ',' or '}' after property value in JSON at position 7 (line 1 column 8)",
		`JSON.parse('{"a": 1,\n "b"}')`:            "Expected ':' after property name in JSON at position 13 (line 2 column 5)",
		`JSON.parse('["é😀" 1]')`:                   "Expected ',' or ']' after array element in JSON at position 7 (line 1 column 7)",
		`JSON.parse('01')`:                         "Unexpected number in JSON at position 0 (line 1 column 1)",
		`JSON.parse('-')`:                          "No number after minus sign in JSON at position 0 (line 1 column 1)",
		`JSON.parse('"a\nb"')`:                     "Bad control character in string literal in JSON at position 2 (line 1 column 3)",
		`JSON.parse('[é]')`:                        "Unexpected token '\\u00e9' in JSON",
		`JSON.parse('{"a":')`:                      "Unexpected end of JSON input",
		`missing`:                                  "missing is not defined",
		`null[0]`:                                  "cannot read property '0' of null",
		`undefined["a b"]`:                         "cannot read property 'a b' of undefined",
		`null[{}]`:                                 "cannot read property of null",
		`Object.keys(null)`:                        "Cannot convert undefined or null to object",
		`1n + 1`:                                   "cannot convert BigInt to number",
		`new (() => 1)`:                            "not a constructor",
		`({ toString: null, valueOf: null }) + ""`: "cannot convert object to primitive value",
	} {
		assert.Equal(t, want, evalText(t, rt, "try { "+code+" } catch (e) { e.message }"), code)
	}
}

// Programs with an own pool of runtimes call this function of earlier versions.
func TestUpdateStackTop(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})

	done := make(chan struct{})
	go func() {
		defer close(done)
		rt.Call("QJS_UpdateStackTop", rt.Raw())
	}()
	<-done

	assert.Equal(t, "3", evalText(t, rt, "1 + 2"))
}

// The parent of the directory is the directory itself.
func TestFilesOfCWD(t *testing.T) {
	dir := t.TempDir()
	require.NoError(t, os.MkdirAll(filepath.Join(dir, "sub"), 0o755))
	require.NoError(t, os.WriteFile(filepath.Join(dir, "a.txt"), []byte("a"), 0o600))
	require.NoError(t, os.WriteFile(filepath.Join(dir, "sub", "b.txt"), []byte("b"), 0o600))

	rt := newTestRuntime(t, qjs.Option{CWD: dir})
	value, err := rt.Eval("files.js", qjs.Code(`[
		std.loadFile("a.txt"), std.loadFile("/sub/b.txt"), std.loadFile("sub/../a.txt"), std.loadFile("../a.txt"),
		os.mkdir("new"), os.rename("a.txt", "new/c.txt"), std.loadFile("new/c.txt"), os.stat("a.txt")[1] !== 0,
		os.remove("new/c.txt"), os.remove("new"), os.readdir("sub")[0].sort().join(" "),
	].join()`))
	require.NoError(t, err)
	defer value.Free()

	assert.Equal(t, "a,b,a,a,0,0,a,true,0,0,. .. b.txt", value.String())
}
