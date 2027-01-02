package qjs_test

import (
	"bytes"
	"context"
	"fmt"
	"strings"
	"sync"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"

	"github.com/fastschema/qjs"
)

// library needs enough time to be worth a copy.
func library(name string) string {
	var code strings.Builder

	fmt.Fprintf(&code, "const all = globalThis.%s = {calls: 0, map: new Map(), list: []};\n", name)

	for i := range 300 {
		fmt.Fprintf(&code, `all.f%d = function(a, b) { all.calls++; const k = a + "%d"; all.map.set(k, {a, b}); return k + all.map.get(k).b; };
			all.list.push(all.f%d(%d, "x"), {text: "value " + %d, at: [%d, %d / 7]});`+"\n", i, i, i, i, i, i, i)
	}

	return "{" + code.String() + "for (let i = 0; i < 9; i++) JSON.stringify(all.list) }"
}

const libraryState = `(lib) => [lib.calls, lib.map.size, lib.list.length, lib.list[2], JSON.stringify(lib.list[3]),
	lib.f7(1, "b"), lib.f299("c", "d"), lib.calls].join()`

const wantedState = `300,300,600,11x,{"text":"value 1","at":[1,0.14285714285714285]},17b,c299d,302`

// prepare creates runtimes until one of them is a copy, and some more. It takes longer if there was a copy
// before that was dropped.
func prepare(t *testing.T, option qjs.Option, setup func(i int, rt *qjs.Runtime)) {
	t.Helper()

	before := qjs.CopiedEvaluations()

	for i := 0; i < 9 || i < 400 && qjs.CopiedEvaluations() == before; i++ {
		rt, err := qjs.New(option)
		require.NoError(t, err)
		setup(i, rt)
		rt.Close()
	}

	assert.Greater(t, qjs.CopiedEvaluations(), before, "no evaluation was copied")
}

func TestCopiedEvaluation(t *testing.T) {
	first, second := library("first"), library("second")

	prepare(t, qjs.Option{}, func(i int, rt *qjs.Runtime) {
		c := rt.Context()

		// Each function belongs to its own runtime.
		c.SetFunc("number", func(this *qjs.This) (*qjs.Value, error) { return this.Context().NewInt64(int64(i)), nil })
		c.Global().SetPropertyStr("config", must(qjs.ToJsValue(c, map[string]any{"name": "Alice", "list": []int{1, 2}})))

		result := must(c.Eval("first.js", qjs.Code(first+";globalThis.saved = number; ({a: first.calls})")))
		assert.Equal(t, `{"a":300}`, must(result.JSONStringify()))
		result.Free()

		c.SetFunc("later", func(*qjs.This) (*qjs.Value, error) { return c.NewString(fmt.Sprint("later ", i)), nil })
		must(c.Eval("second.js", qjs.Code(second)))

		state := must(c.Eval("state.js", qjs.Code(libraryState)))
		for _, name := range []string{"first", "second"} {
			value := must(c.Invoke(state, c.NewUndefined(), c.Global().GetPropertyStr(name)))
			assert.Equal(t, wantedState, value.String())
		}

		assert.Equal(t, fmt.Sprintf("%d,%d,later %d,Alice,1,2", i, i, i),
			must(c.Eval("calls.js", qjs.Code("[number(), saved(), later(), config.name, config.list].join()"))).String())
	})
}

// What a script gets from outside is never copied.
func TestNotCopiedEvaluation(t *testing.T) {
	seen := map[string]map[string]bool{}

	for i := range 9 {
		for name, code := range map[string]string{
			"random":      "String(Math.random())",
			"now":         "String(performance.now())",
			"time":        "String(performance.timeOrigin)",
			"date":        "String(Date.now() + performance.now() + Math.random())",
			"random only": "Math.random(); globalThis.x = 1; String(performance.timeOrigin + performance.now())",
			"function":    "String(number())",
		} {
			rt, c := startRuntime(t)
			c.SetFunc("number", func(this *qjs.This) (*qjs.Value, error) { return this.Context().NewInt64(int64(i)), nil })

			value, err := c.Eval("test.js", qjs.Code(library("lib")+";"+code))
			require.NoError(t, err)

			if seen[name] == nil {
				seen[name] = map[string]bool{}
			}

			text := value.String()
			assert.False(t, seen[name][text], "%s gave %s again", name, text)
			seen[name][text] = true

			rt.Close()
		}
	}
}

// The random numbers and the time of a copy are those of its own runtime.
func TestCopiedEvaluationStartsNew(t *testing.T) {
	code := library("lib")
	seen := map[string]bool{}

	prepare(t, qjs.Option{}, func(_ int, rt *qjs.Runtime) {
		must(rt.Eval("lib.js", qjs.Code(code)))

		text := must(rt.Eval("test.js", qjs.Code("[Math.random(), performance.timeOrigin].join()"))).String()
		assert.False(t, seen[text])
		seen[text] = true

		now := must(rt.Eval("test.js", qjs.Code("performance.now()"))).Float64()
		assert.True(t, now >= 0 && now < 60_000, now)
	})
}

// Runtimes that did something else before do not get the copy.
func TestEvaluationAfterOtherCalls(t *testing.T) {
	code := library("lib") + "; String(globalThis.before)"

	for i := range 12 {
		rt, c := startRuntime(t)
		want := "undefined"

		if i%2 == 1 {
			want = fmt.Sprint(i % 4)
			c.Global().SetPropertyStr("before", c.NewInt32(int32(i%4)))
		}

		value, err := c.Eval("test.js", qjs.Code(code))
		require.NoError(t, err)
		assert.Equal(t, want, value.String())
		rt.Close()
	}
}

// A large library needs more memory than a new runtime has.
func TestCopiedEvaluationGrows(t *testing.T) {
	code := library("lib") + "; globalThis.big = Array.from({length: 50000}, (_, i) => ({i, text: 'text ' + i}))"
	check := `(() => { let sum = 0; for (const e of big) { if (e.text !== "text " + e.i) return -1; sum += e.i } return sum })()`

	prepare(t, qjs.Option{DisableJIT: true}, func(_ int, rt *qjs.Runtime) {
		must(rt.Eval("lib.js", qjs.Code(code)))
		assert.Equal(t, int64(1249975000), must(rt.Eval("check.js", qjs.Code(check))).Int64())
		must(rt.Eval("more.js", qjs.Code("for (let i = 0; i < 1e5; i++) big[i % 50000] = {i: i % 50000, text: 'text ' + i % 50000}")))
		assert.Equal(t, int64(1249975000), must(rt.Eval("check.js", qjs.Code(check))).Int64())
	})
}

func TestCopiedModulesAndBytecode(t *testing.T) {
	rt, c := startRuntime(t)
	code := library("lib")
	module, err := c.Compile("lib.mjs", qjs.Code(code+";export const calls = lib.calls; export default lib.f1(1, 2)"), qjs.TypeModule())
	require.NoError(t, err)
	rt.Close()

	prepare(t, qjs.Option{}, func(_ int, rt *qjs.Runtime) {
		must(rt.Load("lib.mjs", qjs.Bytecode(module)))
		assert.Equal(t, "112 300", must(rt.Eval("main.mjs", qjs.TypeModule(),
			qjs.Code(`import value, {calls} from "lib.mjs"; export default value + " " + calls`))).String())
		assert.Equal(t, "302,301", must(rt.Eval("test.js", qjs.Code("lib.f2(1, 2); [lib.calls, lib.map.size].join()"))).String())
	})
}

// A copy must not run when the context is done.
func TestCopiedEvaluationContext(t *testing.T) {
	code := library("lib")
	evaluate := func(rt *qjs.Runtime) error {
		_, err := rt.Eval("lib.js", qjs.Code(code))

		return err
	}

	ctx, cancel := context.WithCancel(context.Background())
	option := qjs.Option{Context: ctx, CloseOnContextDone: true}

	prepare(t, option, func(_ int, rt *qjs.Runtime) { require.NoError(t, evaluate(rt)) })

	rt, _ := startRuntime(t, option)

	cancel()
	require.ErrorIs(t, evaluate(rt), context.Canceled)
}

// Code that writes runs each time.
func TestEvaluationThatWrites(t *testing.T) {
	code := library("lib") + ";console.log('lines', lib.calls); print('more')"

	for range 9 {
		var output bytes.Buffer

		rt, _ := startRuntime(t, qjs.Option{Stdout: &output})
		must(rt.Eval("lib.js", qjs.Code(code)))
		rt.Close()
		assert.Equal(t, "lines 300\nmore\n", output.String())
	}
}

// The machine code of the runtime that was copied does not belong to the others.
func TestCopiedEvaluationWithMachineCode(t *testing.T) {
	code := library("lib") + `; globalThis.sum = (n) => { let s = 0; for (let i = 0; i < n; i++) s += i % 7; return s };
		globalThis.words = (text) => text.replace(/[a-z]+/g, (w) => w.length); sum(200000) + words("some words here ".repeat(500)).length`

	prepare(t, qjs.Option{}, func(_ int, rt *qjs.Runtime) {
		assert.Equal(t, int64(599994+3000), must(rt.Eval("lib.js", qjs.Code(code))).Int64())
		assert.Equal(t, "599994,4 5 4 4 5 4 ", must(rt.Eval("test.js",
			qjs.Code(`[sum(200000), words("some words here ".repeat(2))].join()`))).String())
		assert.Equal(t, int64(2999997), must(rt.Eval("test.js", qjs.Code("sum(1000000)"))).Int64())
	})
}

// Go can have values from before the copy.
func TestValuesBeforeCopiedEvaluation(t *testing.T) {
	first, second := library("first"), library("second")

	prepare(t, qjs.Option{}, func(i int, rt *qjs.Runtime) {
		c := rt.Context()
		values := []*qjs.Value{must(c.Eval("short.js", qjs.Code("({text: 'short'})")))}

		for _, code := range []string{first, second} {
			value := c.NewObject()
			value.SetPropertyStr("text", c.NewString(strings.Repeat("text ", 100)))
			values = append(values, value, must(c.Eval("lib.js", qjs.Code(code+"; ({text: 'result'})"))))
		}

		got := make([]string, len(values))
		for k, value := range values {
			value.SetPropertyStr("number", c.NewInt64(int64(i)))
			got[k] = must(value.JSONStringify())
			value.Free()
		}

		object := fmt.Sprintf(`{"text":"%s","number":%d}`, strings.Repeat("text ", 100), i)
		result := fmt.Sprintf(`{"text":"result","number":%d}`, i)
		assert.Equal(t, []string{fmt.Sprintf(`{"text":"short","number":%d}`, i), object, result, object, result}, got)
	})
}

// The time limit alone does not prevent copies, and starts again after them.
func TestCopiedEvaluationTimeLimit(t *testing.T) {
	code := library("lib") + "; { let n = 0; for (let i = 0; i < 3e5; i++) n += i; globalThis.total = n }"

	prepare(t, qjs.Option{MaxExecutionTime: 300}, func(_ int, rt *qjs.Runtime) {
		must(rt.Eval("lib.js", qjs.Code(code)))
		assert.Equal(t, "44999850000", must(rt.Eval("test.js", qjs.Code("String(total)"))).String())
	})

	rt, _ := startRuntime(t, qjs.Option{MaxExecutionTime: 300})
	must(rt.Eval("lib.js", qjs.Code(code)))

	_, err := rt.Eval("test.js", qjs.Code("for (;;) {}"))
	require.ErrorContains(t, err, "interrupted")
	assert.Equal(t, int64(300), must(rt.Eval("test.js", qjs.Code("lib.calls"))).Int64())
}

// Copies of more code than fits are dropped, but not the one that all runtimes use.
func TestManyCopiedEvaluations(t *testing.T) {
	code := library("lib")

	for range 4 {
		for i := range 30 {
			rt, err := qjs.New()
			require.NoError(t, err)
			must(rt.Eval("lib.js", qjs.Code(code)))
			must(rt.Eval("big.js", qjs.Code(fmt.Sprintf("globalThis.big = new Uint8Array(2e6).fill(%d); big[7]", i))))
			assert.Equal(t, fmt.Sprintf("300,%d", i), must(rt.Eval("test.js", qjs.Code("[lib.calls, big[1e6]].join()"))).String())
			rt.Close()
		}
	}

	prepare(t, qjs.Option{}, func(_ int, rt *qjs.Runtime) { must(rt.Eval("lib.js", qjs.Code(code))) })
}

// Maps with the same keys give the same objects, whatever order Go has for them.
func TestCopiedEvaluationAfterMaps(t *testing.T) {
	code := library("lib")

	prepare(t, qjs.Option{}, func(i int, rt *qjs.Runtime) {
		c := rt.Context()
		small, large := map[string]int{}, map[string]any{}

		for k := range 20 {
			small[fmt.Sprint("key ", k)] = k
		}

		for k := range 500 {
			large[fmt.Sprint("key ", k)] = i
		}

		c.Global().SetPropertyStr("small", must(qjs.ToJsValue(c, small)))
		must(rt.Eval("lib.js", qjs.Code(code)))
		c.Global().SetPropertyStr("large", must(qjs.ToJsValue(c, large)))

		assert.Equal(t, fmt.Sprintf("20,19,500,%d,300", i), must(rt.Eval("test.js", qjs.Code(
			`[Object.keys(small).length, small["key 19"], Object.keys(large).length, large["key 499"], lib.calls].join()`))).String())
	})
}

// Other goroutines can add functions while one evaluates the code.
func TestCopiedEvaluationWithOtherGoroutines(t *testing.T) {
	code := library("lib")

	for range 40 {
		rt, c := startRuntime(t)

		var group sync.WaitGroup
		for k := range 4 {
			group.Add(1)

			go func() {
				defer group.Done()

				if k == 0 {
					must(rt.Eval("lib.js", qjs.Code(code)))

					return
				}

				fn := c.Function(func(this *qjs.This) (*qjs.Value, error) { return c.NewInt32(int32(k)), nil })
				c.Global().SetPropertyStr(fmt.Sprint("number", k), fn)
			}()
		}

		group.Wait()
		assert.Equal(t, "1,2,3,300", must(rt.Eval("test.js",
			qjs.Code("[number1(), number2(), number3(), lib.calls].join()"))).String())
		rt.Close()
	}
}
