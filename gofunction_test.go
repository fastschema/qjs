package qjs_test

import (
	"errors"
	"fmt"
	"math/rand"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"testing"
	"unsafe"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"

	"github.com/fastschema/qjs"
)

// A Go function behaves like a function that a script in sloppy mode has declared.
func TestGoFunctionInScripts(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	ctx := rt.Context()

	ctx.SetFunc("count", func(this *qjs.This) (*qjs.Value, error) {
		return this.Context().NewInt32(int32(len(this.Args()))), nil
	})
	ctx.SetFunc("setX", func(this *qjs.This) (*qjs.Value, error) {
		this.Value.SetPropertyStr("x", this.Context().NewInt32(5))

		return this.Context().NewInt32(1), nil
	})
	ctx.SetFunc("self", func(this *qjs.This) (*qjs.Value, error) {
		return this.Value.Clone(), nil
	})
	ctx.SetFunc("fail", func(*qjs.This) (*qjs.Value, error) {
		return nil, errors.New("failed in Go")
	})

	for _, test := range []struct{ code, want string }{
		{"[count(), count(1, 2, 3), count.apply(null, Array(50).fill(1)), count.bind(null, 1)(2)]", "0,3,50,2"},
		{"[typeof count, count.name, count.length, count instanceof Function]", "function,QJS_FunctionProxy,0,true"},
		{"Object.getPrototypeOf(count) === Function.prototype", "true"},
		{"Object.prototype.toString.call(count)", "[object Function]"},
		{"JSON.stringify({ count, list: [count] })", `{"list":[null]}`},

		{"self() === globalThis && self.call(null) === globalThis", "true"},
		{"[typeof self.call('abc'), self.call('abc').length]", "object,3"},
		{"(() => { const o = {}; return self.call(o) === o })()", "true"},

		{"[new setX().x, new setX() instanceof setX, new setX().constructor === setX]", "5,true,true"},
		{"new (class A extends setX { get y() { return this.x + 1 } })().y", "6"},
		{"Reflect.construct(setX, [], Array) instanceof Array", "true"},
		{"new (new Proxy(setX, {}))() instanceof setX", "true"},
		{"setX.prototype.z = 9; new setX().z", "9"},
		{"count.prototype = { w: 3 }; new count().w", "3"},
		{"Object.getOwnPropertyNames(Object.getOwnPropertyDescriptor(self, 'prototype').value).join()", "constructor"},
		{"Object.freeze(self); typeof new self()", "object"},

		{"(() => { try { new fail() } catch (e) { return e.message } })()", "failed in Go"},
	} {
		ctx.Global().SetPropertyStr("code", ctx.NewString(test.code))

		value, err := rt.Eval("test.js", qjs.Code("String((0, eval)(code))"))
		if assert.NoError(t, err, test.code) {
			assert.Equal(t, test.want, value.String(), test.code)
			value.Free()
		}
	}
}

// A function owns its entry in the registry, also when it has a prototype.
func TestGoFunctionIsReleased(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	ctx := rt.Context()
	before := rt.RegistryLen()

	for _, use := range []string{"f()", "f.prototype.x = 1", "new f()", "f.self = f"} {
		for range 10 {
			ctx.SetFunc("f", func(this *qjs.This) (*qjs.Value, error) { return this.Context().NewUndefined(), nil })
			evalInt(t, rt, use+"; delete globalThis.f; 1")
		}
	}

	collect := must(rt.Eval("gc.js", qjs.Code("import * as std from 'qjs:std'; std.gc(); export default 1"), qjs.TypeModule()))
	defer collect.Free()

	assert.LessOrEqual(t, rt.RegistryLen(), before+1)
}

// Go functions keep some of the values that they get, in each way that is possible, while the garbage
// collector runs, and scripts and functions call each other.
func TestKeptValuesOfManyCalls(t *testing.T) {
	stop := make(chan struct{})

	var collector sync.WaitGroup

	collector.Add(1)

	go func() {
		defer collector.Done()

		for {
			select {
			case <-stop:
				return
			default:
				runtime.GC()
			}
		}
	}()

	var wait sync.WaitGroup

	for seed := range int64(4) {
		wait.Add(1)

		go func() {
			defer wait.Done()
			checkKeptValues(t, rand.New(rand.NewSource(seed)))
		}()
	}

	wait.Wait()
	close(stop)
	collector.Wait()
}

func checkKeptValues(t *testing.T, random *rand.Rand) {
	t.Helper()

	rt, err := qjs.New()
	if !assert.NoError(t, err) {
		return
	}

	defer rt.Close()

	c := rt.Context()

	// The text is known when the value is kept, and must be the same later.
	type kept struct {
		text  string
		value func() *qjs.Value
	}

	var list []kept

	keep := func(value *qjs.Value) {
		text := value.String()

		switch random.Intn(6) {
		case 0:
			list = append(list, kept{text, func() *qjs.Value { return value }})
		case 1:
			// Only the handle stays.
			copied := *value
			list = append(list, kept{text, func() *qjs.Value { return &copied }})
		case 2:
			value.Free()
		}
	}

	c.SetFunc("raw", func(this *qjs.This) (*qjs.Value, error) {
		for _, arg := range this.Args()[1:] {
			keep(arg)
		}

		if depth := this.Args()[0].Int32(); depth > 0 {
			return c.Eval("nested.js", qjs.Code(fmt.Sprintf("run(%d, 5)", depth-1)))
		}

		switch random.Intn(20) {
		case 0:
			return nil, errors.New("an error")
		case 1:
			panic("a panic")
		default:
			return c.NewString("result"), nil
		}
	})

	typed, err := qjs.FuncToJS(c, func(number int, text string, value *qjs.Value, plain qjs.Value) string {
		keep(value)
		keep(&plain)

		return fmt.Sprint(number, text)
	})
	if !assert.NoError(t, err) {
		return
	}

	c.Global().SetPropertyStr("typed", typed)

	simple, err := qjs.FuncToJS(c, func(number int, text string) (string, error) {
		if number%7 == 6 {
			return "", errors.New("an error")
		}

		return text + strconv.Itoa(number), nil
	})
	if !assert.NoError(t, err) {
		return
	}

	c.Global().SetPropertyStr("simple", simple)

	_, err = c.Eval("run.js", qjs.Code(`
		let count = 0;
		const make = () => ({toString() { return this.text }, text: "object " + ++count});
		function run(depth, calls) {
			for (let i = 0; i < calls; i++) {
				try {
					raw(i % 5 ? 0 : depth, make(), "text " + ++count, i, make(), make(), "more " + ++count);
				} catch (error) {
					if (!/an error|a panic/.test(error)) throw error;
				}
				if (typed(i, "text", make(), "plain " + ++count) !== i + "text") throw new Error("wrong result");
				try {
					if (simple(i, "text" + count) !== "text" + count + i) throw new Error("wrong text");
				} catch (error) {
					if (i % 7 !== 6 || !/an error/.test(error)) throw error;
				}
			}
			return count;
		}`))
	if !assert.NoError(t, err) {
		return
	}

	for range 30 {
		_, err := c.Eval("test.js", qjs.Code(fmt.Sprintf("run(%d, %d)", random.Intn(3), 1+random.Intn(60))))
		if !assert.NoError(t, err) {
			return
		}

		for _, value := range list {
			if !assert.Equal(t, value.text, value.value().String()) {
				return
			}
		}

		// The garbage collector can free these now.
		random.Shuffle(len(list), func(i, j int) { list[i], list[j] = list[j], list[i] })
		list = list[:len(list)/2]
	}
}

// The arguments before one that can not be converted are freed.
func TestArgumentsOfFailedConversion(t *testing.T) {
	rt, c := startRuntime(t)

	value, err := c.Eval("test.js", qjs.Code("(...args) => args.length"))
	require.NoError(t, err)

	call, err := qjs.JsFuncToGo(value, func(string, any) (int, error) { return 0, nil })
	require.NoError(t, err)

	text := strings.Repeat("x", 10000)
	fail := func(count int) {
		for range count {
			_, err := call(text, unsafe.Pointer(t))
			require.Error(t, err)
		}
	}

	fail(10)

	size := rt.Mem().Size()

	fail(1000)
	assert.LessOrEqual(t, rt.Mem().Size(), size+1<<20)
}
