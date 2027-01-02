package qjs_test

import (
	"strings"
	"testing"

	"github.com/fastschema/qjs"
)

type benchItem struct {
	ID     int      `json:"id"`
	Name   string   `json:"name"`
	Price  float64  `json:"price"`
	Active bool     `json:"active"`
	Tags   []string `json:"tags"`
}

func newBenchItems(count int) []benchItem {
	items := make([]benchItem, count)
	for i := range items {
		items[i] = benchItem{ID: i, Name: "Alice", Price: 1.5, Active: true, Tags: []string{"a", "b"}}
	}

	return items
}

func newBenchRuntime(b *testing.B) *qjs.Context {
	b.Helper()

	rt, err := qjs.New()
	if err != nil {
		b.Fatal(err)
	}

	b.Cleanup(rt.Close)
	b.ReportAllocs()

	return rt.Context()
}

func mustBench[T any](b *testing.B) func(value T, err error) T {
	b.Helper()

	return func(value T, err error) T {
		if err != nil {
			b.Fatal(err)
		}

		return value
	}
}

func BenchmarkCallJS(b *testing.B) {
	c := newBenchRuntime(b)
	must := mustBench[*qjs.Value](b)

	b.Run("Invoke", func(b *testing.B) {
		b.ReportAllocs()

		fn := must(c.Eval("x.js", qjs.Code("(a, b) => a + b")))
		one, two, this := c.NewInt32(1), c.NewInt32(2), c.NewUndefined()

		for range b.N {
			must(c.Invoke(fn, this, one, two)).Free()
		}
	})
	b.Run("GoFunc", func(b *testing.B) {
		b.ReportAllocs()

		value := must(c.Eval("x.js", qjs.Code("(a, b) => a + b")))
		add := mustBench[func(int, int) (int, error)](b)(
			qjs.JsFuncToGo(value, func(int, int) (int, error) { return 0, nil }))

		for range b.N {
			mustBench[int](b)(add(1, 2))
		}
	})
	b.Run("Eval", func(b *testing.B) {
		b.ReportAllocs()

		for range b.N {
			must(c.Eval("x.js", qjs.Code("1 + 2"))).Free()
		}
	})
}

// BenchmarkCallGo measures one call of a Go function in a loop of a script.
func BenchmarkCallGo(b *testing.B) {
	c := newBenchRuntime(b)
	must := mustBench[*qjs.Value](b)
	loop := must(c.Eval("x.js", qjs.Code("(fn, count, arg) => { for (let i = 0; i < count; i++) fn(i, arg) }")))
	text := c.NewString("Hello, Alice")

	functions := []struct {
		name string
		fn   *qjs.Value
	}{
		{"Function", c.Function(func(this *qjs.This) (*qjs.Value, error) { return this.Args()[0], nil })},
		{"Int", must(qjs.FuncToJS(c, func(a int) int { return a }))},
		{"String", must(qjs.FuncToJS(c, func(_ int, text string) string { return text }))},
	}

	for _, function := range functions {
		b.Run(function.name, func(b *testing.B) {
			b.ReportAllocs()
			must(c.Invoke(loop, c.NewUndefined(), function.fn, c.NewInt64(int64(b.N)), text)).Free()
		})
	}
}

func BenchmarkConvert(b *testing.B) {
	c := newBenchRuntime(b)
	must := mustBench[*qjs.Value](b)

	for _, size := range []struct {
		name  string
		count int
	}{{"1", 1}, {"50", 50}} {
		items := newBenchItems(size.count)
		value := must(qjs.ToJsValue(c, items))
		text := mustBench[string](b)(value.JSONStringify())
		plain := c.ParseJSON(text)
		maps := mustBench[any](b)(qjs.ToGoValue[any](plain))

		b.Run("StructToJS/"+size.name, func(b *testing.B) {
			b.ReportAllocs()

			for range b.N {
				must(qjs.ToJsValue(c, items)).Free()
			}
		})
		b.Run("MapToJS/"+size.name, func(b *testing.B) {
			b.ReportAllocs()

			for range b.N {
				must(qjs.ToJsValue(c, maps)).Free()
			}
		})
		b.Run("ToGoStruct/"+size.name, func(b *testing.B) {
			b.ReportAllocs()

			for range b.N {
				mustBench[[]benchItem](b)(qjs.ToGoValue[[]benchItem](plain))
			}
		})
		b.Run("ToGoMap/"+size.name, func(b *testing.B) {
			b.ReportAllocs()

			for range b.N {
				mustBench[any](b)(qjs.ToGoValue[any](plain))
			}
		})
		b.Run("ParseJSON/"+size.name, func(b *testing.B) {
			b.ReportAllocs()

			for range b.N {
				c.ParseJSON(text).Free()
			}
		})
		b.Run("JSONStringify/"+size.name, func(b *testing.B) {
			b.ReportAllocs()

			for range b.N {
				mustBench[string](b)(plain.JSONStringify())
			}
		})
	}
}

func BenchmarkString(b *testing.B) {
	c := newBenchRuntime(b)

	for _, size := range []struct {
		name string
		text string
	}{{"16", "Alice and Bob 16"}, {"64K", strings.Repeat("Hello, Alice. :)", 4<<10)}} {
		b.Run("ToJS/"+size.name, func(b *testing.B) {
			b.ReportAllocs()

			for range b.N {
				c.NewString(size.text).Free()
			}
		})
		b.Run("ToGo/"+size.name, func(b *testing.B) {
			b.ReportAllocs()

			value := c.NewString(size.text)
			defer value.Free()

			for range b.N {
				_ = value.String()
			}
		})
	}
}

func BenchmarkRuntime(b *testing.B) {
	must := mustBench[*qjs.Runtime](b)

	b.Run("New", func(b *testing.B) {
		b.ReportAllocs()

		for range b.N {
			must(qjs.New()).Close()
		}
	})
	b.Run("Pool", func(b *testing.B) {
		b.ReportAllocs()

		pool := qjs.NewPool(1, qjs.Option{})

		for range b.N {
			pool.Put(must(pool.Get()))
		}

		must(pool.Get()).Close()
	})
}
