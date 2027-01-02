package qjs_test

import (
	"context"
	"fmt"
	"io"
	"runtime"
	"runtime/pprof"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/fastschema/qjs"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// Each of these uses another function of QuickJS that calls itself.
func TestDeepRecursion(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})

	for name, code := range map[string]string{
		"function":    "(function f() { return f() + 1 })()",
		"arguments":   "(function f(...a) { return f(...a, 1) })()",
		"getter":      "const o = { get a() { return this.a } }; o.a",
		"proxy":       "let p = {}; for (let i = 0; i < 1e5; i++) p = new Proxy(p, {}); p.a",
		"sort":        "(function f() { [2, 1].sort(f) })()",
		"replace":     "(function f() { 'a'.replace(/a/, f) })()",
		"to string":   "const a = []; a[0] = { toString() { return String(a) + `${a[0]}` } }; String(a)",
		"json":        "let j = []; for (let i = 0; i < 1e5; i++) j = [j]; JSON.stringify(j)",
		"json parse":  "JSON.parse('['.repeat(1e6))",
		"parser":      "eval('('.repeat(1e6))",
		"array":       "eval('['.repeat(1e6))",
		"flat":        "let f = []; for (let i = 0; i < 1e5; i++) f = [f]; f.flat(Infinity)",
		"regexp":      "new RegExp('('.repeat(1e6))",
		"constructor": "class A { constructor() { new A() } } new A()",
		"generator":   "function* g() { yield* g() } [...g()]",
		"bound":       "let b = () => 1; for (let i = 0; i < 2e4; i++) b = b.bind(); b()",
		"reflect":     "(function f() { Reflect.apply(f, null, []) })()",
	} {
		t.Run(name, func(t *testing.T) {
			value, err := rt.Eval("test.js", qjs.Code("{"+code+"}; 'done'"))
			if err == nil {
				value.Free()
			}

			require.NotErrorIs(t, err, qjs.ErrRuntimeUnusable)
			assert.Equal(t, "3", evalText(t, rt, "1 + 2"))
		})
	}
}

// A Go function that scripts call can call scripts again.
func TestDeepRecursionThroughGo(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	rt.Context().SetFunc("nested", func(this *qjs.This) (*qjs.Value, error) {
		return this.Context().Eval("nested.js", qjs.Code("nested()"))
	})

	_, err := rt.Eval("test.js", qjs.Code("nested()"))
	require.ErrorContains(t, err, "stack")
	require.NotErrorIs(t, err, qjs.ErrRuntimeUnusable)
	assert.Equal(t, "3", evalText(t, rt, "1 + 2"))
}

func TestContextStopsScripts(t *testing.T) {
	// The first two runtimes can need more time than the scripts have. The others are copies.
	newTestRuntime(t, qjs.Option{CloseOnContextDone: true})
	newTestRuntime(t, qjs.Option{CloseOnContextDone: true})

	for name, code := range map[string]string{
		"loop":      "for (;;) {}",
		"function":  "function f() {} for (;;) f()",
		"sort":      "for (;;) [3, 2, 1].sort((a, b) => a - b)",
		"regexp":    `/^(?=(a+))(?:a|\1)*(?:a|\1)*b/.test("a".repeat(1e5))`,
		"json":      "const o = Array(1000).fill({ a: 1 }); for (;;) JSON.parse(JSON.stringify(o))",
		"generator": "function* g() { for (;;) yield 1 } for (const x of g()) {}",
		"promise":   "const f = () => Promise.resolve().then(f); f(); 1",
	} {
		t.Run(name, func(t *testing.T) {
			ctx, cancel := context.WithTimeout(context.Background(), 500*time.Millisecond)
			defer cancel()

			rt := newTestRuntime(t, qjs.Option{Context: ctx, CloseOnContextDone: true})
			start := time.Now()
			value, err := rt.Eval("test.js", qjs.Code(code), qjs.FlagAsync())

			if err == nil {
				_, err = value.Await()
			}

			require.ErrorIs(t, err, qjs.ErrRuntimeUnusable)
			require.ErrorIs(t, err, context.DeadlineExceeded)
			assert.Less(t, time.Since(start), 10*time.Second)
		})
	}
}

func TestExitCode(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	_, err := rt.Eval("test.js", qjs.Code("std.exit(3)"))

	var exit *qjs.ExitError

	require.ErrorAs(t, err, &exit)
	assert.Equal(t, 3, exit.Code)
	assert.False(t, rt.IsUsable())
}

func TestMemoryGrows(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{MemoryLimit: 200 << 20})
	assert.Equal(t, "104857600 1 2", evalText(t, rt, `
		const a = new Uint8Array(100 << 20); a[0] = 1; a[a.length - 1] = 2;
		[a.length, a[0], a[a.length - 1]].join(" ")`))
	assert.Greater(t, rt.Mem().Size(), uint32(100<<20))

	_, err := rt.Eval("test.js", qjs.Code("const all = []; for (;;) all.push(new Uint8Array(1 << 20))"))
	require.ErrorContains(t, err, "out of memory")
	assert.Equal(t, "3", evalText(t, rt, "1 + 2"))
}

// The memory of the machine code must not be used after it was released.
func TestMemoryAfterClose(t *testing.T) {
	rt := must(qjs.New())
	memory := rt.Mem()
	text := rt.NewStringHandle("text")
	rt.Close()

	assert.Zero(t, memory.Size())

	_, err := memory.ReadUint32(uint32(text.Raw()))
	require.Error(t, err)
	_, err = memory.Read(uint32(text.Raw()), 4)
	require.Error(t, err)
	require.Error(t, memory.Write(uint32(text.Raw()), []byte("a")))
}

func TestCloseWhileGoFunctionRuns(t *testing.T) {
	for range 20 {
		rt := must(qjs.New())
		started, finish := make(chan struct{}), make(chan struct{})

		rt.Context().SetFunc("wait", func(this *qjs.This) (*qjs.Value, error) {
			close(started)
			<-finish

			return this.Context().NewString("result"), nil
		})

		failure := make(chan error)

		go func() {
			_, err := rt.Eval("test.js", qjs.Code("wait() + 'a'.repeat(1000)"))
			failure <- err
		}()

		<-started
		rt.Close()

		// The next runtime can get the address of the closed one.
		other := newTestRuntime(t, qjs.Option{})
		close(finish)
		require.ErrorIs(t, <-failure, qjs.ErrRuntimeClosed)
		assert.Equal(t, "3", evalText(t, other, "1 + 2"))
	}
}

// The garbage collector, the scheduler and the profiler of Go look at goroutines that run
// the machine code.
func TestRuntimeOfGoWithMachineCode(t *testing.T) {
	if err := pprof.StartCPUProfile(io.Discard); err == nil {
		defer pprof.StopCPUProfile()
	}

	stop := make(chan struct{})

	var background, group sync.WaitGroup

	background.Add(1)

	go func() {
		defer background.Done()

		for {
			select {
			case <-stop:
				return
			case <-time.After(time.Millisecond):
				runtime.GC()
				runtime.Stack(make([]byte, 1<<16), true)
			}
		}
	}()

	for i := range 2 * runtime.GOMAXPROCS(0) {
		group.Add(1)

		go func() {
			defer group.Done()

			rt := must(qjs.New())
			defer func() { rt.Close() }()

			// The stack of the goroutine grows, so Go moves it.
			grow := func(rt *qjs.Runtime) *qjs.Runtime {
				rt.Context().SetFunc("grow", func(this *qjs.This) (*qjs.Value, error) {
					return this.Context().NewInt32(int32(growStack(int(this.Args()[0].Int32())))), nil
				})

				return rt
			}
			rt = grow(rt)

			for j := range 20 {
				text := fmt.Sprintf("%d-%d", i, j)
				value, err := rt.Eval("test.js", qjs.Code(`{
					let sum = 0;
					for (let i = 0; i < 20000; i++) sum += JSON.parse(JSON.stringify([i, "`+text+`"]))[0];
					for (let i = 0; i < 50; i++) sum += grow(i);
					"`+text+` " + sum;
				}`))

				if assert.NoError(t, err) {
					assert.Equal(t, text+" 199991225", value.String())
					value.Free()
				}

				if j%5 == 4 {
					rt.Close()
					rt = grow(must(qjs.New()))
				}
			}
		}()
	}

	group.Wait()
	close(stop)
	background.Wait()
}

// The garbage collector stops all goroutines, so it must not wait until a script ends.
func TestScriptsDoNotStopOtherGoroutines(t *testing.T) {
	for name, code := range map[string]string{
		"loop":   "let s = 0; for (;;) s++",
		"calls":  "const f = (n) => n + 1; for (let i = 0; ; i = f(i)) {}",
		"regexp": `/^(?=(a+))(?:a|\1)*(?:a|\1)*b/.test("a".repeat(1e5))`,
	} {
		t.Run(name, func(t *testing.T) {
			ctx, cancel := context.WithCancel(context.Background())
			rt := newTestRuntime(t, qjs.Option{Context: ctx, CloseOnContextDone: true})
			done := make(chan error)

			go func() {
				_, err := rt.Eval("test.js", qjs.Code(code))
				done <- err
			}()

			time.Sleep(20 * time.Millisecond)

			start := time.Now()
			for range 10 {
				runtime.GC()
			}

			assert.Less(t, time.Since(start), 2*time.Second)
			cancel()
			require.ErrorIs(t, <-done, context.Canceled)
		})
	}
}

//go:noinline
func growStack(depth int) int {
	if depth == 0 {
		return 0
	}

	var space [512]byte

	return growStack(depth-1) + 1 + int(space[depth%len(space)])
}

func TestManyRuntimes(t *testing.T) {
	count := 200
	if strconv.IntSize == 32 {
		// The address space is small.
		count = 20
	}

	runtimes := make([]*qjs.Runtime, count)

	for i := range runtimes {
		runtimes[i] = must(qjs.New())
		evalText(t, runtimes[i], fmt.Sprintf("globalThis.n = %d", i))
	}

	for i, rt := range runtimes {
		assert.Equal(t, fmt.Sprint(i), evalText(t, rt, "n"))
		rt.Close()
	}
}

func TestNumbersOfMachineCode(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	assert.Equal(t, strings.Join([]string{
		"0.30000000000000004", "NaN", "-0", "2147483648", "-2147483648", "4294967295", "3", "-4", "2", "-0",
		"1.7976931348623157e+308", "5e-324", "0.1", "true", "-1", "1e+21", "9007199254740993n", "0",
	}, " "), evalText(t, rt, `
		const text = (x) => Object.is(x, -0) ? "-0" : typeof x === "bigint" ? x + "n" : String(x);
		const x = 0.1, y = 10;
		[0.1 + 0.2, 0 / 0, -0, 2 ** 31, (2 ** 31) | 0, -1 >>> 0, Math.floor(3.7), Math.floor(-3.2), Math.round(1.5),
			Math.round(-0.4), Number.MAX_VALUE, Number.MIN_VALUE, x * y - y * x + x, Math.fround(0.1) !== 0.1,
			~~-1.9, 1e21, 2n ** 53n + 1n, x * y - 1].map(text).join(" ")`))
}
