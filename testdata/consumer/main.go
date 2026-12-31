// This program uses qjs from another module, as applications do. Go 1.22.0 can create
// wrong code when both modules compile the same generic function, and the tests of the
// package can not find that. CI runs this program with Go 1.22.0.
package main

import (
	"errors"
	"fmt"
	"io/fs"
	"log"
	"reflect"

	"github.com/fastschema/qjs"
)

type user struct {
	Name string           `json:"name"`
	Tags []string         `json:"tags"`
	Rows []map[string]any `json:"rows"`
}

func check[T any](ctx *qjs.Context, code string, expected T) {
	value, err := ctx.Eval("test.js", qjs.Code(code))
	if err != nil {
		log.Fatalf("%s: %v", code, err)
	}
	defer value.Free()

	result, err := qjs.ToGoValue[T](value)
	if err != nil || !reflect.DeepEqual(result, expected) {
		log.Fatalf("%s: got %v (%v), expected %v", code, result, err, expected)
	}
}

func main() {
	rt, err := qjs.New(qjs.Option{ModuleLoader: func(name string) (string, error) {
		if name == "lib/numbers.js" {
			return "export const one = 1; export default [1, 2]", nil
		}

		return "", fs.ErrNotExist
	}})
	if err != nil {
		log.Fatal(err)
	}
	defer rt.Close()

	ctx := rt.Context()

	alice := user{Name: "Alice", Tags: []string{"a"}, Rows: []map[string]any{{"id": int64(1)}}}
	for name, input := range map[string]any{
		"alice": alice,
		"count": func(u user, rows []map[string]any, extra ...any) int { return len(u.Tags) + len(rows) + len(extra) },
	} {
		value, err := qjs.ToJsValue(ctx, input)
		if err != nil {
			log.Fatal(err)
		}

		ctx.Global().SetPropertyStr(name, value)
	}

	check(ctx, "'text'", "text")
	check(ctx, "true", true)
	check(ctx, "1.5", 1.5)
	check[any](ctx, "2", int64(2))
	check[any](ctx, "null", nil)
	check[any](ctx, "[1, {a: [null, 'b']}]", []any{int64(1), map[string]any{"a": []any{nil, "b"}}})
	check(ctx, "[1, 2]", []int{1, 2})
	check(ctx, "[1, 2]", [2]int{1, 2})
	check(ctx, "new Set(['a'])", []string{"a"})
	check(ctx, "new Map([['a', 1]])", map[string]int{"a": 1})
	check(ctx, "new Uint8Array([1, 2])", []byte{1, 2})
	check(ctx, "({a: ['b']})", map[string][]string{"a": {"b"}})
	check(ctx, "alice", alice)
	check[any](ctx, "alice", alice)
	check(ctx, "count(alice, [{}, {}], 1, 'a')", 5)

	exports, err := ctx.Eval("lib/numbers.js", qjs.FlagExports())
	if err != nil {
		log.Fatal(err)
	}

	numbers, err := qjs.ToGoValue[map[string]any](exports)
	if err != nil || !reflect.DeepEqual(numbers, map[string]any{"one": int64(1), "default": []any{int64(1), int64(2)}}) {
		log.Fatalf("exports: got %v (%v)", numbers, err)
	}

	exports.Free()

	errCause := errors.New("cause")
	ctx.SetFunc("fail", func(*qjs.This) (*qjs.Value, error) { return nil, errCause })

	if _, err = ctx.Eval("fail.js", qjs.Code("fail()")); !errors.Is(err, errCause) {
		log.Fatalf("the Go error is lost: %v", err)
	}

	number := qjs.GoNumberToJs(ctx, uint8(7))
	fmt.Println("ok", number.Int32())
}
