package qjs_test

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"math/rand"
	"os"
	"path/filepath"
	"sync"
	"testing"
	"time"

	"github.com/fastschema/qjs"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
	"github.com/tetratelabs/wazero"
)

const counterScript = `
	globalThis.count = 0;
	globalThis.settings = new Map([["name", "original"]]);
	globalThis.next = () => ++count;
`

func newSnapshot(t *testing.T, option qjs.Option, code string) *qjs.Snapshot {
	t.Helper()

	rt := must(qjs.New(option))
	defer rt.Close()

	evalText(t, rt, code+";1")

	snapshot, err := rt.Snapshot()
	require.NoError(t, err)

	return snapshot
}

func TestSnapshot(t *testing.T) {
	t.Run("copies have their own state", func(t *testing.T) {
		snapshot := newSnapshot(t, qjs.Option{}, counterScript)
		first, second := must(snapshot.New()), must(snapshot.New())

		defer first.Close()
		defer second.Close()

		assert.Equal(t, "2", evalText(t, first, `next(); settings.set("name", "changed"); next()`))
		assert.Equal(t, "1 original", evalText(t, second, "next() + ' ' + settings.get('name')"))
	})

	t.Run("the original goes on", func(t *testing.T) {
		rt := must(qjs.New())
		defer rt.Close()

		evalText(t, rt, counterScript+"next()")

		snapshot := must(rt.Snapshot())
		assert.Equal(t, "2", evalText(t, rt, "next()"))

		again := must(snapshot.New())
		defer again.Close()

		assert.Equal(t, "2", evalText(t, again, "next()"))
	})

	t.Run("recycle", func(t *testing.T) {
		snapshot := newSnapshot(t, qjs.Option{}, counterScript)
		rt := must(snapshot.New())

		for range 20 {
			assert.Equal(t, "1", evalText(t, rt, `
				Array.prototype.map = null; settings = undefined; globalThis.extra = "x".repeat(10000); next()`))

			old, oldMemory := rt, rt.Mem()
			value := must(old.Eval("old.js", qjs.Code("({ a: 1 })")))
			rt = must(snapshot.Recycle(old))

			// The closed runtime can not reach the memory any more.
			assert.False(t, old.IsUsable())
			assert.Zero(t, oldMemory.Size())

			_, err := oldMemory.Read(8, 8)
			require.Error(t, err)

			_, err = value.Invoke("toString")
			require.ErrorIs(t, err, qjs.ErrRuntimeUnusable)
			old.Close()

			assert.Equal(t, "function original undefined",
				evalText(t, rt, `typeof [].map + " " + settings.get("name") + " " + typeof extra`))
		}

		rt.Close()
	})

	t.Run("recycle a runtime that can not be used again", func(t *testing.T) {
		file := filepath.Join(t.TempDir(), "data.txt")
		require.NoError(t, os.WriteFile(file, []byte("text"), 0o600))

		snapshot := newSnapshot(t, qjs.Option{CWD: filepath.Dir(file)}, counterScript)

		for name, use := range map[string]func(rt *qjs.Runtime){
			"closed":      func(rt *qjs.Runtime) { rt.Close() },
			"more memory": func(rt *qjs.Runtime) { evalText(t, rt, "globalThis.a = new Array(1e6).fill(1); 1") },
			"open file":   func(rt *qjs.Runtime) { evalText(t, rt, "globalThis.f = std.open('data.txt', 'r'); 1") },
		} {
			rt := must(snapshot.New())
			memory := rt.Mem()

			use(rt)

			next := must(snapshot.Recycle(rt))
			assert.False(t, rt.IsUsable(), name)
			assert.NotSame(t, memory, next.Mem(), name)
			assert.Equal(t, "1 undefined undefined", evalText(t, next, "next() + ' ' + typeof a + ' ' + typeof f"), name)
			next.Close()
		}

		next, err := snapshot.Recycle(nil)
		require.NoError(t, err)
		next.Close()
	})

	t.Run("go functions", func(t *testing.T) {
		rt := must(qjs.New())
		defer rt.Close()

		rt.Context().SetFunc("hello", func(this *qjs.This) (*qjs.Value, error) {
			return this.Context().NewString("hello " + this.Args()[0].String()), nil
		})
		rt.Context().SetFunc("wrong", func(*qjs.This) (*qjs.Value, error) {
			return rt.Context().NewString("from the original"), nil
		})
		rt.Context().SetAsyncFunc("later", func(this *qjs.This) {
			go func() {
				time.Sleep(time.Millisecond)

				_ = this.Promise().Resolve(this.Context().NewString("later"))
			}()
		})
		rt.Context().Global().SetPropertyStr("add", must(qjs.ToJsValue(rt.Context(), func(a, b int) []int {
			return []int{a + b}
		})))

		snapshot := must(rt.Snapshot())
		held := rt.RegistryLen()
		next := must(snapshot.New())

		for range 3 {
			assert.Equal(t, held, next.RegistryLen())
			assert.Equal(t, "hello you 5", evalText(t, next, "hello('you') + ' ' + add(2, 3)[0]"))

			_, err := next.Eval("test.js", qjs.Code("wrong()"))
			require.ErrorContains(t, err, "belongs to another runtime")

			assert.Equal(t, "later", evalText(t, next, "later()"))

			next = must(snapshot.Recycle(next))
		}

		global, other := next.Context().Global(), rt.Context().NewString("other")
		_, err := global.InvokeJS("hello", other)
		require.ErrorContains(t, err, "belongs to another runtime")

		for _, use := range []func(){
			func() { global.GetProperty(other) },
			func() { global.SetProperty(next.Context().NewString("other"), other) },
			func() { global.SetPropertyStr("other", other) },
			func() { global.SetPropertyIndex(1, other) },
			func() { next.Context().Throw(other) },
		} {
			assert.PanicsWithError(t, "the value belongs to another runtime, use the context of This", use)
		}

		// Values that are not in the memory can be used everywhere.
		global.SetPropertyStr("number", rt.Context().NewInt32(5))
		assert.Equal(t, "5 undefined", evalText(t, next, "number + ' ' + typeof other"))
		next.Close()
	})

	t.Run("not while a script runs", func(t *testing.T) {
		rt := must(qjs.New())
		defer rt.Close()

		rt.Context().SetFunc("snapshot", func(*qjs.This) (*qjs.Value, error) {
			_, err := rt.Snapshot()

			return nil, err
		})

		_, err := rt.Eval("test.js", qjs.Code("snapshot()"))
		require.ErrorContains(t, err, "while a script runs")
	})

	t.Run("unusable runtime", func(t *testing.T) {
		rt := must(qjs.New())
		rt.Close()

		_, err := rt.Snapshot()
		require.ErrorIs(t, err, qjs.ErrRuntimeUnusable)
	})

	t.Run("not supported", func(t *testing.T) {
		rt := must(qjs.New(qjs.Option{DisableBuildCache: true}))
		defer rt.Close()

		_, err := rt.Snapshot()
		require.ErrorContains(t, err, "DisableBuildCache")
	})
}

func TestSnapshotOptions(t *testing.T) {
	t.Run("limits", func(t *testing.T) {
		snapshot := newSnapshot(t, qjs.Option{MaxExecutionTime: 50, MemoryLimit: 8 << 20, MaxStackSize: 50 << 10}, counterScript)
		rt := must(snapshot.New())

		for range 3 {
			_, err := rt.Eval("test.js", qjs.Code("while (true) {}"))
			require.ErrorContains(t, err, "interrupted")

			_, err = rt.Eval("test.js", qjs.Code("(function f() { f() })()"))
			require.ErrorContains(t, err, "Maximum call stack")

			_, err = rt.Eval("test.js", qjs.Code("new ArrayBuffer(16 << 20)"))
			require.ErrorContains(t, err, "out of memory")

			rt = must(snapshot.Recycle(rt))
		}

		rt.Close()
	})

	t.Run("new runtimes do not share limits", func(t *testing.T) {
		limited := must(qjs.New(qjs.Option{MaxExecutionTime: 50}))
		defer limited.Close()

		_, err := limited.Eval("test.js", qjs.Code("while (true) {}"))
		require.ErrorContains(t, err, "interrupted")

		rt := must(qjs.New())
		defer rt.Close()

		assert.Equal(t, "done", evalText(t, rt, "const end = Date.now() + 100; while (Date.now() < end); 'done'"))
	})

	t.Run("random numbers and clocks", func(t *testing.T) {
		snapshot := newSnapshot(t, qjs.Option{}, counterScript)
		seen := map[string]bool{}
		rt := must(snapshot.New())

		time.Sleep(60 * time.Millisecond)

		for range 10 {
			rt = must(snapshot.Recycle(rt))
			seen[evalText(t, rt, "Math.random()")] = true
			assert.Equal(t, "true", evalText(t, rt, "performance.now() < 50 && Math.abs(performance.timeOrigin - Date.now()) < 50"))
		}

		rt.Close()
		assert.Len(t, seen, 10)
		assert.Equal(t, "random 0 true false true", evalText(t, must(qjs.New()), `
			const d = Object.getOwnPropertyDescriptor(Math, "random");
			[d.value.name, d.value.length, d.writable, d.enumerable, d.configurable].join(" ")`))
	})

	t.Run("module config and loader", func(t *testing.T) {
		loaded := 0
		option := qjs.Option{
			ModuleConfig: func(config wazero.ModuleConfig) wazero.ModuleConfig { return config.WithEnv("STAGE", "test") },
			ModuleLoader: func(name string) (string, error) {
				loaded++

				return "export const name = '" + name + "'", nil
			},
		}
		snapshot := newSnapshot(t, option, `import("./one.js").then((m) => { globalThis.one = m.name })`)
		assert.Equal(t, 1, loaded)

		rt := must(snapshot.New())
		for range 3 {
			assert.Equal(t, "one.js test", evalText(t, rt, `globalThis.one + " " + std.getenv("STAGE")`))

			value, err := rt.Eval("test.js", qjs.Code(`import { name } from "./two.js"; export default name`), qjs.TypeModule())
			require.NoError(t, err)
			assert.Equal(t, "two.js", value.String())

			rt = must(snapshot.Recycle(rt))
		}

		rt.Close()
		assert.Equal(t, 4, loaded)
	})

	t.Run("module config that panics", func(t *testing.T) {
		calls := 0
		option := qjs.Option{ModuleConfig: func(config wazero.ModuleConfig) wazero.ModuleConfig {
			if calls++; calls > 1 {
				panic("config error")
			}

			return config
		}}
		snapshot := newSnapshot(t, option, counterScript)

		_, err := snapshot.New()
		require.ErrorContains(t, err, "config error")

		_, err = qjs.New(option)
		require.ErrorContains(t, err, "config error")
	})

	t.Run("canceled context", func(t *testing.T) {
		ctx, cancel := context.WithCancel(context.Background())
		snapshot := newSnapshot(t, qjs.Option{Context: ctx, CloseOnContextDone: true}, counterScript)
		rt := must(snapshot.New())

		cancel()

		_, err := rt.Eval("test.js", qjs.Code("while (true) {}"))
		require.ErrorIs(t, err, context.Canceled)

		// Other runtimes with the same options are not affected.
		other := must(qjs.New(qjs.Option{CloseOnContextDone: true}))
		defer other.Close()

		assert.Equal(t, "2", evalText(t, other, "1 + 1"))
	})
}

func TestCloseWritesFiles(t *testing.T) {
	dir := t.TempDir()
	write := func(name string) string {
		return fmt.Sprintf(`globalThis.f = std.open(%q, "w"); f.puts("text"); 1`, name)
	}

	rt := must(qjs.New(qjs.Option{CWD: dir}))
	snapshot := must(rt.Snapshot())
	evalText(t, rt, write("closed.txt"))
	rt.Close()

	rt = must(snapshot.New())
	evalText(t, rt, write("recycled.txt"))
	must(snapshot.Recycle(rt)).Close()

	for _, name := range []string{"closed.txt", "recycled.txt"} {
		data, err := os.ReadFile(filepath.Join(dir, name))
		require.NoError(t, err)
		assert.Equal(t, "text", string(data), name)
	}
}

func TestSnapshotMemory(t *testing.T) {
	const (
		page   = 4096
		pages  = 64
		offset = 3 * page
	)

	random := rand.New(rand.NewSource(1))
	// fill changes some pages, and in some of them only one byte.
	fill := func(memory []byte) {
		for start := 0; start < len(memory); start += page {
			switch random.Intn(4) {
			case 0:
				random.Read(memory[start : start+page])
			case 1:
				memory[start+random.Intn(page)]++
			case 2:
				clear(memory[start : start+page])
			}
		}
	}

	for range 300 {
		state := make([]byte, pages*page)
		fill(state)

		// The memory of a recycled runtime starts with the same content, the memory of a
		// new one can be smaller.
		memory := bytes.Clone(state[:(offset/page+random.Intn(pages-offset/page+1))*page])
		fill(memory)

		restored := qjs.RestoreMemory(state, memory, offset)
		require.True(t, bytes.Equal(state[offset:], restored[offset:]))
		require.True(t, bytes.Equal(memory[:offset], restored[:offset]))
	}
}

func TestSnapshotPool(t *testing.T) {
	snapshot := newSnapshot(t, qjs.Option{}, counterScript)
	pool := snapshot.NewPool(4, func(rt *qjs.Runtime) error {
		rt.Context().SetFunc("name", func(this *qjs.This) (*qjs.Value, error) {
			return rt.Context().NewString("pool"), nil
		})

		return nil
	})

	var wg sync.WaitGroup

	for worker := range 8 {
		wg.Add(1)

		go func() {
			defer wg.Done()

			for i := range 30 {
				rt, err := pool.Get()
				if !assert.NoError(t, err) {
					return
				}

				value, err := rt.Eval("test.js", qjs.Code(fmt.Sprintf(
					`globalThis.mine = [%d, %d]; Map.prototype.get = null; next() + name() + mine`, worker, i,
				)))
				if assert.NoError(t, err) {
					assert.Equal(t, fmt.Sprintf("1pool%d,%d", worker, i), value.String())
					value.Free()
				}

				pool.Put(rt)
			}
		}()
	}

	wg.Wait()

	failing := snapshot.NewPool(1, func(*qjs.Runtime) error { return errors.New("setup error") })
	_, err := failing.Get()
	require.ErrorContains(t, err, "setup error")
}
