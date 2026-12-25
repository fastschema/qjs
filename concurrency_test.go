package qjs_test

import (
	"context"
	"runtime"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/fastschema/qjs"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func startRuntime(t *testing.T, options ...qjs.Option) (*qjs.Runtime, *qjs.Context) {
	t.Helper()

	rt, err := qjs.New(options...)
	require.NoError(t, err)
	t.Cleanup(rt.Close)

	return rt, rt.Context()
}

func evalString(t *testing.T, ctx *qjs.Context, code string) string {
	t.Helper()

	value, err := ctx.Eval("test.js", qjs.Code(code))
	require.NoError(t, err)

	defer value.Free()

	return value.String()
}

// Goroutines settle promises while the script allocates memory and calls Go.
func TestSettlePromisesFromGoroutines(t *testing.T) {
	_, ctx := startRuntime(t)

	ctx.SetFunc("sync", func(this *qjs.This) (*qjs.Value, error) {
		runtime.Gosched()

		return this.Context().NewString(this.Args()[0].String()), nil
	})
	ctx.SetAsyncFunc("load", func(this *qjs.This) {
		go func() {
			id := this.Args()[0].Int32()
			if id%7 == 0 {
				time.Sleep(time.Millisecond)
			}

			result := this.Context().NewObject()
			result.SetPropertyStr("id", this.Context().NewInt32(id))
			result.SetPropertyStr("text", this.Context().NewString("value"))
			assert.NoError(t, this.Promise().Resolve(result))
			result.Free()
		}()
	})

	for range 10 {
		value, err := ctx.Eval("test.js", qjs.TypeModule(), qjs.Code(`
			let total = 0;
			for (let round = 0; round < 5; round++) {
				const pending = [];
				for (let i = 0; i < 40; i++) {
					pending.push(load(i));
					sync('x' + i);
				}
				for (const result of await Promise.all(pending)) {
					if (result.text !== 'value') throw new Error('wrong text');
					total += result.id;
				}
			}
			export default total;
		`))
		require.NoError(t, err)
		assert.Equal(t, int32(5*40*39/2), value.Int32())
		value.Free()
	}
}

func TestUseRuntimeFromGoroutines(t *testing.T) {
	_, ctx := startRuntime(t)

	ctx.SetFunc("nested", func(this *qjs.This) (*qjs.Value, error) {
		return this.Context().Eval("nested.js", qjs.Code("[1, 2, 3].length"))
	})

	var group sync.WaitGroup

	for worker := range 8 {
		group.Add(1)

		go func() {
			defer group.Done()

			for i := range 30 {
				value, err := ctx.ParseJSON(`{"list":[1,2,3]}`), error(nil)
				if (worker+i)%2 == 0 {
					value.Free()
					value, err = ctx.Eval("test.js", qjs.Code("({list: [1, 2, nested()]})"))
				}

				if !assert.NoError(t, err) {
					return
				}

				result, err := qjs.ToGoValue[map[string][]int](value)
				assert.NoError(t, err)
				assert.Equal(t, map[string][]int{"list": {1, 2, 3}}, result)
				value.Free()
			}
		}()
	}

	group.Wait()
}

// A script that waits for a timer must notice a promise that Go settles.
func TestSettledPromiseInterruptsTimer(t *testing.T) {
	_, ctx := startRuntime(t)

	ctx.SetAsyncFunc("soon", func(this *qjs.This) {
		go func() {
			time.Sleep(20 * time.Millisecond)
			assert.NoError(t, this.Promise().Resolve(this.Context().NewInt32(1)))
		}()
	})

	start := time.Now()
	value, err := ctx.Eval("test.js", qjs.TypeModule(), qjs.Code(`
		import * as os from 'qjs:os';
		const timer = os.setTimeout(() => {}, 5000);
		const result = await soon();
		os.clearTimeout(timer);
		export default result;
	`))
	require.NoError(t, err)
	assert.Equal(t, int32(1), value.Int32())
	assert.Less(t, time.Since(start), 4*time.Second)
	value.Free()
}

func TestSettlePromiseAfterClose(t *testing.T) {
	rt, ctx := startRuntime(t)

	settle := make(chan func() error, 1)

	ctx.SetAsyncFunc("load", func(this *qjs.This) {
		settle <- func() error {
			result := this.Context().NewString("late")
			defer result.Free()

			return this.Promise().Resolve(result)
		}
	})

	value, err := ctx.Eval("test.js", qjs.Code("load(); 1"))
	require.NoError(t, err)
	value.Free()
	rt.Close()

	assert.ErrorIs(t, (<-settle)(), qjs.ErrRuntimeClosed)

	_, err = ctx.Eval("test.js", qjs.Code("1"))
	assert.ErrorIs(t, err, qjs.ErrRuntimeClosed)
	_, err = qjs.ToJsValue(ctx, map[string]any{"a": 1})
	assert.ErrorIs(t, err, qjs.ErrRuntimeClosed)
}

func TestCloseWhileGoroutinesUseRuntime(t *testing.T) {
	for range 5 {
		rt, ctx := startRuntime(t)

		var group sync.WaitGroup

		for range 4 {
			group.Add(1)

			go func() {
				defer group.Done()

				for {
					value, err := ctx.Eval("test.js", qjs.Code("({a: 'b'})"))
					if err != nil {
						assert.ErrorIs(t, err, qjs.ErrRuntimeClosed)

						return
					}

					value.Free()
				}
			}()
		}

		time.Sleep(5 * time.Millisecond)
		rt.Close()
		group.Wait()
	}
}

func TestCloseInGoFunction(t *testing.T) {
	rt, ctx := startRuntime(t)

	ctx.SetFunc("close", func(*qjs.This) (*qjs.Value, error) {
		rt.Close()

		return nil, nil
	})

	_, err := ctx.Eval("test.js", qjs.Code("close(); 1"))
	assert.ErrorIs(t, err, qjs.ErrRuntimeUnusable)
	assert.False(t, rt.IsUsable())
}

func TestContextDoneWhileWaiting(t *testing.T) {
	goCtx, cancel := context.WithCancel(context.Background())
	defer cancel()

	_, ctx := startRuntime(t, qjs.Option{Context: goCtx, CloseOnContextDone: true})
	start := time.Now()
	time.AfterFunc(50*time.Millisecond, cancel)

	_, err := ctx.Eval("test.js", qjs.TypeModule(), qjs.Code("await new Promise(() => {})"))
	assert.ErrorIs(t, err, qjs.ErrRuntimeUnusable)
	assert.Less(t, time.Since(start), 10*time.Second)
}

func TestExecutionTimeOfNestedCalls(t *testing.T) {
	_, ctx := startRuntime(t, qjs.Option{MaxExecutionTime: 200})

	var calls atomic.Int32

	ctx.SetFunc("nested", func(this *qjs.This) (*qjs.Value, error) {
		calls.Add(1)

		return this.Context().Eval("nested.js", qjs.Code("1"))
	})

	_, err := ctx.Eval("test.js", qjs.Code("for (;;) nested()"))
	require.ErrorContains(t, err, "interrupted")
	assert.Positive(t, calls.Load())
	assert.Equal(t, "2", evalString(t, ctx, "1 + 1"))
}
