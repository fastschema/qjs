//go:build ((linux || darwin || windows) && (amd64 || arm64)) || (linux && arm)

package qjs

import (
	"bytes"
	"context"
	"runtime"
	"sync"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// makeTemplate creates runtimes until there is a template.
func makeTemplate(t *testing.T) *template {
	t.Helper()

	for range 5 {
		rt, err := New()
		require.NoError(t, err)
		rt.Close()
	}

	current := templates.ready.Load()
	require.NotNil(t, current, "new runtimes differ in more than their addresses")

	return current
}

func TestTemplate(t *testing.T) {
	current := makeTemplate(t)

	// A runtime that was created in full has the same memory as a copy of the template.
	full := newRuntime(Option{Context: context.Background()})
	reserved, err := newRegion(stackEnd-stackFactor*maxJSStack-stackReserve, regionSizeFor(0))
	require.NoError(t, err)

	full.instance, err = newInstanceIn(full, reserved, stackEnd-stackFactor*maxJSStack-stackReserve)
	require.NoError(t, err)
	full.useInstance()

	defer full.Close()

	assert.Equal(t, current.state, full.createState())
	used, ok := full.instance.usedMemory()
	require.True(t, ok)

	copied := newRuntime(Option{Context: context.Background()})
	copied.instance, err = newInstanceIn(copied, full.instance.region, int(full.instance.memory.start))
	require.NoError(t, err)

	expected := bytes.Clone(used)
	clear(used)
	current.copyTo(copied.instance)
	assert.True(t, bytes.Equal(expected, used))
}

func TestRegionsAreCleanWhenUsedAgain(t *testing.T) {
	makeTemplate(t)

	var wait sync.WaitGroup

	for range 8 {
		wait.Add(1)

		go func() {
			defer wait.Done()

			for range 50 {
				rt, err := New()
				if !assert.NoError(t, err) {
					return
				}

				used, _ := rt.instance.usedMemory()
				rest := rt.instance.memory.data[stateOffset+len(used):]
				assert.Equal(t, len(rest), bytes.Count(rest, []byte{0}))

				value, err := rt.Eval("a.js", Code(`
					var before = typeof secret;
					globalThis.secret = "text of Alice ".repeat(20000) + Math.random();
					Array.prototype.extra = 1;
					before + [].extra + performance.timeOrigin`))
				if assert.NoError(t, err) {
					assert.Contains(t, value.String(), "undefined1")
				}

				rt.Close()
			}
		}()
	}

	wait.Wait()
	runtime.GC()
}

// Copies must not share what depends on the time or on random numbers.
func TestCopiesDiffer(t *testing.T) {
	makeTemplate(t)

	seen := map[string]bool{}

	for range 20 {
		rt, err := New(Option{MaxExecutionTime: 1000, MemoryLimit: 8 << 20})
		require.NoError(t, err)

		value, err := rt.Eval("a.js", Code(`
			const time = performance.timeOrigin;
			if (Math.abs(time - Date.now()) > 1000 || performance.now() > 1000) throw new Error("wrong time " + time);
			if (Object.getOwnPropertyDescriptor(performance, "timeOrigin").configurable) throw new Error("configurable");
			String(Math.random())`))
		require.NoError(t, err)

		seen[value.String()] = true

		_, err = rt.Eval("b.js", Code("const list = []; for (;;) list.push('x'.repeat(1000) + list.length)"))
		require.Error(t, err)
		rt.Close()
	}

	assert.Len(t, seen, 20)

	_, err := New(Option{MemoryLimit: 1000})
	require.Error(t, err)
}

// Two runtimes that started at the same time do not show what depends on it, for example what a script has made
// of performance.timeOrigin.
func TestCompareNeedsOtherStart(t *testing.T) {
	first := &evaluated{data: make([]byte, 20*wordSize)}
	for i := range first.kept {
		first.kept[i] = keptWord{word: uint32(i), source: uint32(i)}
	}

	second := *first
	second.data = bytes.Clone(first.data)

	for i := range second.kept {
		assert.False(t, second.compare(first))

		second.data[i*wordSize]++
	}

	assert.True(t, second.compare(first))
}
