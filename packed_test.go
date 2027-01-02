package qjs_test

import (
	"errors"
	"fmt"
	"runtime"
	"strings"
	"testing"

	"github.com/fastschema/qjs"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// upperName has its own way to read JSON.
type upperName string

func (n *upperName) UnmarshalJSON(data []byte) error {
	if string(data) == `"bad"` {
		return errors.New("bad name")
	}

	*n = upperName(strings.ToUpper(strings.Trim(string(data), `"`)))

	return nil
}

type packedUser struct {
	Name  upperName      `json:"name"`
	Age   int8           `json:"age"`
	Tags  []string       `json:"tags"`
	Extra map[string]any `json:"extra"`
}

func toGo[T any](t *testing.T, c *qjs.Context, code string) (T, error) {
	t.Helper()

	value, err := c.Eval("test.js", qjs.Code(code))
	require.NoError(t, err)

	defer value.Free()

	return qjs.ToGoValue[T](value)
}

func TestObjectsToGo(t *testing.T) {
	_, c := startRuntime(t)

	user, err := toGo[packedUser](t, c, `({name: "Alice", age: 42, tags: ["a", "é"], extra: {n: [1, 2.5, null]}})`)
	require.NoError(t, err)
	assert.Equal(t, packedUser{
		Name: "ALICE", Age: 42, Tags: []string{"a", "é"},
		Extra: map[string]any{"n": []any{int64(1), 2.5, nil}},
	}, user)

	for code, message := range map[string]string{
		`({name: "bad"})`:                      "bad name",
		`({age: 128})`:                         "overflow",
		`({tags: 5})`:                          "'Tags'",
		`({get name() { throw Error("no") }})`: "no",
	} {
		_, err = toGo[packedUser](t, c, code)
		require.ErrorContains(t, err, message, code)
		assert.False(t, c.HasException())
	}
}

// Reading a value must not run the code of a script more than once.
func TestGettersRunOnce(t *testing.T) {
	_, c := startRuntime(t)

	result, err := toGo[any](t, c, `globalThis.log = [];
		const get = name => { log.push(name); return name };
		[1, {get a() { return get("a") }, b: [2]}, {x: 3}, {get c() { return get("c") }}]`)
	require.NoError(t, err)
	assert.Equal(t, []any{
		int64(1),
		map[string]any{"a": "a", "b": []any{int64(2)}},
		map[string]any{"x": int64(3)},
		map[string]any{"c": "c"},
	}, result)

	log, err := toGo[[]string](t, c, "log")
	require.NoError(t, err)
	assert.Equal(t, []string{"a", "c"}, log)
}

func TestLargeAndDeepValues(t *testing.T) {
	_, c := startRuntime(t)

	type item struct {
		ID   int    `json:"id"`
		Text string `json:"text"`
	}

	items := make([]item, 20000)
	for i := range items {
		items[i] = item{ID: i, Text: fmt.Sprintf("text %d", i)}
	}

	items[7].Text = strings.Repeat("é", 300000)

	value, err := qjs.ToJsValue(c, items)
	require.NoError(t, err)
	c.Global().SetPropertyStr("items", value)

	copied, err := toGo[[]item](t, c, "items.map(item => ({...item}))")
	require.NoError(t, err)
	assert.Equal(t, items, copied)

	var deep any = "end"
	for range 200 {
		deep = map[string]any{"next": deep}
	}

	value, err = qjs.ToJsValue(c, deep)
	require.NoError(t, err)
	c.Global().SetPropertyStr("deep", value)

	result, err := toGo[any](t, c, "const copy = v => v.next ? {next: copy(v.next)} : v; copy(deep)")
	require.NoError(t, err)
	assert.Equal(t, deep, result)
}

// A Go function can keep the values that it gets. They live as long as Go uses them.
func TestKeptArguments(t *testing.T) {
	rt, c := startRuntime(t)

	var kept []*qjs.Value

	c.SetFunc("keep", func(this *qjs.This) (*qjs.Value, error) {
		kept = append(kept, this.Args()...)

		return nil, nil
	})

	_, err := rt.Eval("test.js", qjs.Code(`for (let i = 0; i < 100; i++) keep({i}, "text" + i, 1, [i], {last: i}, () => i)`))
	require.NoError(t, err)

	for range 3 {
		runtime.GC()
		// Values that Go does not use any more are freed now.
		_, err = rt.Eval("test.js", qjs.Code(`for (let i = 0; i < 100; i++) ({i, text: "text" + i})`))
		require.NoError(t, err)
	}

	require.Len(t, kept, 600)

	for i := range 100 {
		args := kept[i*6:]
		assert.Equal(t, fmt.Sprintf(`{"i":%d}`, i), must(args[0].JSONStringify()))
		assert.Equal(t, fmt.Sprintf("text%d", i), args[1].String())
		assert.Equal(t, int32(i), args[4].GetPropertyStr("last").Int32())
		assert.Equal(t, int32(i), must(c.Invoke(args[5], c.NewUndefined())).Int32())
	}
}

// A function that gets no Value only borrows its arguments, also those that it stores.
func TestStoredCallback(t *testing.T) {
	rt, c := startRuntime(t)

	var stored []func(int) (int, error)

	callback, err := qjs.FuncToJS(c, func(fn func(int) (int, error)) { stored = append(stored, fn) })
	require.NoError(t, err)
	c.Global().SetPropertyStr("store", callback)

	_, err = rt.Eval("test.js", qjs.Code("for (let i = 0; i < 50; i++) store(x => x + i)"))
	require.NoError(t, err)
	runtime.GC()

	for i, fn := range stored {
		result, err := fn(1)
		require.NoError(t, err)
		assert.Equal(t, i+1, result)
	}
}

// The memory of a conversion is freed, for each size and also when a part can not be converted.
func TestConversionsReleaseMemory(t *testing.T) {
	rt, c := startRuntime(t)

	_, err := rt.Eval("test.js", qjs.Code(`globalThis.make = (size, kind) => {
		const text = "x".repeat(size / 4), list = [{text}, {text}, {text, more: [text, 1]}];
		if (kind === 1) list.push({get text() { return text }});
		if (kind === 2) list[0].at = new Date(0);
		return kind === 3 ? {list, get text() { return text }} : list;
	}`))
	require.NoError(t, err)

	run := func(count int) {
		for _, size := range []int{100, 1000, 2000, 2600, 3000, 3600, 5000, 20000} {
			for kind := range 4 {
				value, err := c.Eval("test.js", qjs.Code(fmt.Sprintf("make(%d, %d)", size, kind)))
				require.NoError(t, err)

				for range count {
					converted, err := qjs.ToGoValue[any](value)
					require.NoError(t, err)

					copied, err := qjs.ToJsValue(c, converted)
					require.NoError(t, err)
					copied.Free()

					_ = value.String()
					_, err = value.JSONStringify()
					require.NoError(t, err)
				}

				value.Free()
			}
		}
	}

	run(5)

	size := rt.Mem().Size()

	run(100)
	assert.LessOrEqual(t, rt.Mem().Size(), size+1<<20)
}
