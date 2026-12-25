package qjs_test

import (
	"encoding/json"
	"errors"
	"math"
	"runtime"
	"strings"
	"testing"
	"time"

	"github.com/fastschema/qjs"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

type TripBase struct {
	ID   int    `json:"id"`
	Kind string `json:"kind"`
}

type tripUser struct {
	TripBase
	ID      int               `json:"id"`
	Name    string            `json:"name"`
	Tags    []string          `json:"tags"`
	Attrs   map[string]string `json:"attrs"`
	Nick    *string           `json:"nick"`
	Parent  *tripUser         `json:"parent"`
	Created time.Time         `json:"created"`
	Seen    *time.Time        `json:"seen"`
	Raw     json.RawMessage   `json:"raw"`
	Data    []byte            `json:"data"`
	Any     any               `json:"any"`
	Point   complex128        `json:"point"`
	Lists   [][]int           `json:"lists"`
	Pointer []*int            `json:"pointer"`
	Flags   map[bool]int      `json:"flags"`
}

type tripService struct {
	Name  string
	calls int
}

func (s *tripService) Hello(name string) string {
	s.calls++

	return s.Name + " " + name
}

func passThrough(t *testing.T, ctx *qjs.Context, input any, code string) (any, error) {
	t.Helper()

	fn, err := ctx.Eval("test.js", qjs.Code("(v) => { "+code+" }"))
	require.NoError(t, err)

	defer fn.Free()

	value, err := qjs.ToJsValue(ctx, input)
	require.NoError(t, err)

	defer value.Free()

	result, err := ctx.Invoke(fn, ctx.Global(), value)
	if err != nil {
		return nil, err
	}

	defer result.Free()

	return qjs.ToGoValue[any](result)
}

func TestChangesOfScriptsReachGo(t *testing.T) {
	_, ctx := startRuntime(t)

	tests := []struct {
		name     string
		input    any
		code     string
		expected any
	}{
		{"map", map[string]any{"a": 1}, "v.b = 'x'; return v", map[string]any{"a": int64(1), "b": "x"}},
		{"typed map", map[string]int{"a": 1}, "v.b = 2; delete v.a; return v", map[string]int{"b": 2}},
		{"slice", []any{"a"}, "v.push('b'); return v", []any{"a", "b"}},
		{"typed slice", []int{1}, "v.push(2); return v", []int{1, 2}},
		{"struct", TripBase{ID: 1}, "v.kind = 'x'; return v", TripBase{ID: 1, Kind: "x"}},
		{"struct pointer", &TripBase{ID: 1}, "v.id++; return v", &TripBase{ID: 2}},
		{"struct in map", map[string]any{"u": TripBase{ID: 1}}, "v.u.id = 5; return v", map[string]any{"u": TripBase{ID: 5}}},
		{"other type", []int{1}, "v.push('b'); return v", []any{int64(1), "b"}},
		{"changed field type", TripBase{ID: 1}, "v.id = 'abc'; return v", map[string]any{"id": "abc", "kind": ""}},
		{"spread", TripBase{ID: 1}, "return {...v, extra: true}", map[string]any{"id": int64(1), "kind": "", "extra": true}},
		{"property named length", map[string]any{"length": 5}, "return v", map[string]any{"length": int64(5)}},
		{"keys", map[string]any{"a": 1}, "return Object.keys(v).concat(JSON.stringify(v))", []any{"a", `{"a":1}`}},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			result, err := passThrough(t, ctx, test.input, test.code)
			require.NoError(t, err)
			assert.Equal(t, test.expected, result)
		})
	}
}

func TestUnchangedStructKeepsItsContent(t *testing.T) {
	_, ctx := startRuntime(t)

	nick, number := "nick", 7
	seen := time.Date(2024, 1, 2, 3, 4, 5, 0, time.UTC)
	user := tripUser{
		TripBase: TripBase{Kind: "admin"},
		ID:       1,
		Name:     "a\x00b",
		Tags:     []string{"x"},
		Attrs:    map[string]string{"k": "v"},
		Nick:     &nick,
		Parent:   &tripUser{ID: 2},
		Seen:     &seen,
		Raw:      json.RawMessage(`{"a":1}`),
		Data:     []byte{0, 1, 2},
		Any:      &TripBase{ID: 3},
		Point:    complex(1, 2),
		Lists:    [][]int{{1}, nil},
		Pointer:  []*int{&number, nil},
		Flags:    map[bool]int{true: 1, false: 2},
	}

	result, err := passThrough(t, ctx, user, "return v")
	require.NoError(t, err)
	assert.Equal(t, user, result)
}

func TestValuesWithIdentity(t *testing.T) {
	_, ctx := startRuntime(t)

	service := &tripService{Name: "hi"}
	cause := errors.New("cause")
	channel := make(chan int, 1)

	for _, input := range []any{service, cause, channel} {
		value, err := qjs.ToJsValue(ctx, input)
		require.NoError(t, err)
		value.SetPropertyStr("extra", ctx.NewInt32(1))
		assert.True(t, input == must(qjs.ToGoValue[any](value)), "%T", input)
		value.Free()

		result, err := passThrough(t, ctx, map[string]any{"value": input}, "return {list: [v.value]}")
		require.NoError(t, err)
		assert.Equal(t, map[string]any{"list": []any{input}}, result)
	}

	result, err := passThrough(t, ctx, service, "return v.Hello('you')")
	require.NoError(t, err)
	assert.Equal(t, "hi you", result)

	var received *tripService

	accept, err := qjs.ToJsValue(ctx, func(s *tripService) { received = s })
	require.NoError(t, err)
	ctx.Global().SetPropertyStr("accept", accept)

	_, err = passThrough(t, ctx, service, "accept(v)")
	require.NoError(t, err)
	assert.Same(t, service, received)

	double := func(i int) int { return i * 2 }
	result, err = passThrough(t, ctx, map[string]any{"fn": double}, "return v")
	require.NoError(t, err)

	fields, _ := result.(map[string]any)
	fn, ok := fields["fn"].(func(int) int)
	require.True(t, ok)
	assert.Equal(t, 4, fn(2))
}

func TestStringsWithNul(t *testing.T) {
	_, ctx := startRuntime(t)

	text := "a\x00b\x00"
	value := ctx.NewString(text)
	assert.Equal(t, int64(4), value.Len())
	assert.Equal(t, text, value.String())
	value.Free()

	object := ctx.NewObject()
	object.SetPropertyStr(text, ctx.NewInt32(1))
	assert.True(t, object.HasProperty(text))
	assert.False(t, object.HasProperty("a"))

	names, err := object.GetOwnPropertyNames()
	require.NoError(t, err)
	assert.Equal(t, []string{text}, names)
	object.Free()

	assert.Equal(t, "3", evalString(t, ctx, "'x\x00y'.length"))

	parsed := ctx.ParseJSON("1\x00")
	assert.Error(t, extractErr(qjs.ToGoValue[any](parsed)))
}

func TestEmptyCode(t *testing.T) {
	_, ctx := startRuntime(t)

	value, err := ctx.Eval("no-such-file.js", qjs.Code(""))
	require.NoError(t, err)
	assert.True(t, value.IsUndefined())
}

func TestDates(t *testing.T) {
	_, ctx := startRuntime(t)

	for _, date := range []time.Time{
		{},
		time.Date(1500, 1, 2, 3, 4, 5, 6e6, time.UTC),
		time.Date(1969, 12, 31, 23, 59, 59, 999e6, time.UTC),
		time.Date(2500, 1, 1, 0, 0, 0, 0, time.UTC),
	} {
		value := ctx.NewDate(&date)
		result, err := qjs.ToGoValue[time.Time](value)
		require.NoError(t, err)
		assert.True(t, date.Equal(result), "%s != %s", date, result)
		assert.True(t, date.Equal(*value.DateTime()))
		value.Free()
	}

	for _, code := range []string{"new Date(NaN)", "const d = new Date(); d.getTime = () => { throw 1 }; d"} {
		value, err := ctx.Eval("test.js", qjs.Code("{"+code+"}"))
		require.NoError(t, err)
		_, err = qjs.ToGoValue[any](value)
		assert.ErrorContains(t, err, "invalid Date")
		assert.Nil(t, value.DateTime())
		value.Free()
	}

	assert.Equal(t, "2", evalString(t, ctx, "1 + 1"))
}

// Go must not panic because of a value from a script.
func TestUnusualValuesFromScripts(t *testing.T) {
	_, ctx := startRuntime(t)

	for name, code := range map[string]string{
		"symbol":               "Symbol('x')",
		"symbol key":           "({[Symbol('x')]: 1, a: 1})",
		"throwing getter":      "({get a() { throw new Error('getter') }, b: 1})",
		"getter in array":      "Object.defineProperty([1, 2], 0, {get() { throw new Error('getter') }})",
		"throwing toString":    "({toString() { throw new Error('toString') }})",
		"throwing toJSON":      "({toJSON() { throw new Error('toJSON') }})",
		"throwing proxy":       "new Proxy({}, {ownKeys() { throw new Error('trap') }, getPrototypeOf() { throw 1 }})",
		"revoked proxy":        "{ const p = Proxy.revocable({}, {}); p.revoke(); p.proxy }",
		"null prototype":       "Object.create(null)",
		"cycle":                "{ const a = {}; a.a = a; a }",
		"array cycle":          "{ const a = []; a.push(a); a }",
		"set cycle":            "{ const a = new Set(); a.add(a); a }",
		"map cycle":            "{ const a = new Map(); a.set('a', a); a }",
		"fake typed array":     "Object.defineProperty(new Uint8Array(4), 'byteOffset', {value: -1})",
		"fake error":           "Object.defineProperty(new Error('x'), 'stack', {get() { throw 1 }}), ({e: 1})",
		"fake instance":        "Object.create(Map.prototype)",
		"object as map key":    "new Map([[{a: [1]}, 1]])",
		"throwing hasInstance": "({constructor: null, __proto__: {get constructor() { throw 1 }}})",
	} {
		t.Run(name, func(t *testing.T) {
			value, err := ctx.Eval("test.js", qjs.Code(code))
			require.NoError(t, err)

			assert.NotPanics(t, func() {
				_ = value.String()
				_ = value.Type()
				_, _ = value.JSONStringify()
				_, _ = value.GetOwnPropertyNames()
				value.ForEach(func(_, _ *qjs.Value) {})

				_, _ = qjs.ToGoValue[any](value)
				_, _ = qjs.ToGoValue[map[string]any](value)
				_, _ = qjs.ToGoValue[[]string](value)
				_, _ = qjs.ToGoValue[TripBase](value)
				_, _ = qjs.ToGoValue[error](value)
			})

			value.Free()
			assert.Equal(t, "2", evalString(t, ctx, "1 + 1"))
		})
	}
}

func TestSymbolString(t *testing.T) {
	_, ctx := startRuntime(t)

	for code, expected := range map[string]string{
		"Symbol('name')":  "Symbol(name)",
		"Symbol()":        "Symbol()",
		"Symbol.iterator": "Symbol(Symbol.iterator)",
	} {
		value, err := ctx.Eval("test.js", qjs.Code(code))
		require.NoError(t, err)
		assert.Equal(t, expected, value.String())
		value.Free()
	}
}

func TestTextIsNotMistakenForOtherTypes(t *testing.T) {
	_, ctx := startRuntime(t)

	for _, text := range []string{"NaN", "Infinity", "[object Map]", "[object Set]", "[object ArrayBuffer]"} {
		value := ctx.NewString(text)
		assert.Equal(t, "String", value.Type())
		assert.Equal(t, text, must(qjs.ToGoValue[any](value)))
		value.Free()
	}
}

func TestCyclicGoValues(t *testing.T) {
	_, ctx := startRuntime(t)

	cyclicMap := map[string]any{}
	cyclicMap["self"] = cyclicMap
	cyclicSlice := []any{nil}
	cyclicSlice[0] = cyclicSlice

	for _, input := range []any{cyclicMap, cyclicSlice} {
		_, err := qjs.ToJsValue(ctx, input)
		assert.ErrorContains(t, err, "nested too deeply")
	}
}

func TestArgumentsForValueParameters(t *testing.T) {
	_, ctx := startRuntime(t)

	var kept []*qjs.Value

	fn, err := qjs.ToJsValue(ctx, func(first *qjs.Value, rest ...*qjs.Value) {
		kept = append(append(kept, first), rest...)
	})
	require.NoError(t, err)
	ctx.Global().SetPropertyStr("keep", fn)
	assert.Equal(t, "undefined", evalString(t, ctx, "keep({a: 1}, {b: 2}, 'text')"))
	runtime.GC()
	assert.Equal(t, "0", evalString(t, ctx, "for (let i = 0; i < 1000; i++) ({i}); 0"))

	require.Len(t, kept, 3)
	assert.Equal(t, `{"a":1}`, must(kept[0].JSONStringify()))
	assert.Equal(t, `{"b":2}`, must(kept[1].JSONStringify()))
	assert.Equal(t, "text", kept[2].String())

	list, err := ctx.Eval("test.js", qjs.Code("[{a: 1}]"))
	require.NoError(t, err)

	values, err := qjs.ToGoValue[[]*qjs.Value](list)
	list.Free()
	require.NoError(t, err)
	assert.Equal(t, `{"a":1}`, must(values[0].JSONStringify()))
}

func TestFunctionsOutliveTheirValue(t *testing.T) {
	_, ctx := startRuntime(t)

	value, err := ctx.Eval("test.js", qjs.Code("({add: (a, b) => a + b})"))
	require.NoError(t, err)

	result, err := qjs.ToGoValue[struct {
		Add func(a, b int) (int, error) `json:"add"`
	}](value)
	value.Free()
	require.NoError(t, err)

	for range 3 {
		runtime.GC()
		assert.Equal(t, 3, must(result.Add(1, 2)))
	}
}

func TestValuesAreReleased(t *testing.T) {
	rt, ctx := startRuntime(t)

	accept, err := qjs.ToJsValue(ctx, func(map[string]any) {})
	require.NoError(t, err)
	ctx.Global().SetPropertyStr("accept", accept)
	ctx.SetFunc("raw", func(*qjs.This) (*qjs.Value, error) { return nil, nil })

	inputs := map[string]any{
		"map":     map[string]any{"list": []any{1, "a"}},
		"struct":  TripBase{ID: 1},
		"service": &tripService{},
		"func":    func() {},
		"error":   errors.New("x"),
		"channel": make(chan int),
	}

	run := func() {
		for _, input := range inputs {
			value, err := qjs.ToJsValue(ctx, input)
			require.NoError(t, err)
			_, err = qjs.ToGoValue[any](value)
			require.NoError(t, err)
			value.Free()
		}

		proxy := ctx.NewProxyValue(&inputs)
		assert.Equal(t, &inputs, must(qjs.ToGoValue[any](proxy)))
		proxy.Free()
		assert.Equal(t, "0", evalString(t, ctx, "accept({a: [1]}); raw({a: [1]}, 'x'.repeat(100)); 0"))
	}

	run()

	registered := rt.RegistryLen()

	for range 100 {
		run()
	}

	assert.Equal(t, registered, rt.RegistryLen())
}

func TestSpecialNumbers(t *testing.T) {
	_, ctx := startRuntime(t)

	value := ctx.NewFloat64(math.Inf(1))
	assert.True(t, value.IsInfinity())
	assert.Equal(t, "Infinity", value.Type())

	value = ctx.NewFloat64(math.NaN())
	assert.True(t, value.IsNaN())
	assert.False(t, strings.Contains(value.Type(), "Number"))
}

func TestArgumentsAreReleased(t *testing.T) {
	_, ctx := startRuntime(t, qjs.Option{MemoryLimit: 256 << 20})

	accept, err := qjs.ToJsValue(ctx, func(map[string]string) {})
	require.NoError(t, err)
	ctx.Global().SetPropertyStr("accept", accept)
	ctx.SetFunc("raw", func(this *qjs.This) (*qjs.Value, error) {
		// Go frees the arguments after a garbage collection, which takes some time.
		time.Sleep(time.Millisecond)

		return nil, nil
	})

	assert.Equal(t, "done", evalString(t, ctx, `
		for (let i = 0; i < 300; i++) {
			accept({text: String(i % 10).repeat(1 << 10).repeat(1 << 10)});
			raw({text: String(i % 10).repeat(1 << 10).repeat(1 << 10)});
		}
		'done'
	`))
}

// These values need more time or memory than their size in the script suggests.
func TestLimitsOfConvertedValues(t *testing.T) {
	_, ctx := startRuntime(t)

	for code, message := range map[string]string{
		"{ let a = {}; for (let i = 0; i < 100000; i++) a = {a}; a }":                                           "nested too deeply",
		"{ let a = []; for (let i = 0; i < 100000; i++) a = [a]; a }":                                           "nested too deeply",
		"{ let a = new Map(); for (let i = 0; i < 100; i++) a = new Map([['a', a]]); a.set('b', Symbol()); a }": "Symbol",
		"new Proxy({}, {ownKeys() { throw new Error('trap') }})":                                                "trap",
		"{ const a = []; a.length = 4294967295; a }":                                                            "exceeds max",
	} {
		value, err := ctx.Eval("test.js", qjs.Code(code))
		require.NoError(t, err)
		_, err = qjs.ToGoValue[any](value)
		assert.ErrorContains(t, err, message, code)
		value.Free()
	}
}

// A failed send must not affect the next one.
func TestChannelSendAfterFailure(t *testing.T) {
	_, ctx := startRuntime(t)

	channel := make(chan int, 1)
	value, err := qjs.ToJsValue(ctx, channel)
	require.NoError(t, err)
	ctx.Global().SetPropertyStr("channel", value)

	assert.Equal(t, "failed", evalString(t, ctx, "channel.send(1); try { channel.send(2); 'sent' } catch { 'failed' }"))
	assert.Equal(t, 1, <-channel)
	assert.Equal(t, "sent", evalString(t, ctx, "channel.send(3); 'sent'"))
	assert.Equal(t, 3, <-channel)
}
