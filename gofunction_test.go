package qjs_test

import (
	"errors"
	"testing"

	"github.com/stretchr/testify/assert"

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
