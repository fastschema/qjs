package qjs

import (
	"context"
	"sync"
	"time"
)

// gate lets several goroutines use one WASM instance.
//
// An instance can only run one call at a time, but calls can be nested: while a
// call waits for a Go function, or sleeps, other calls can start. They must end
// before the waiting call goes on, because all of them share one stack.
type gate struct {
	mu   sync.Mutex
	cond sync.Cond

	// running is true while WASM code runs or while a goroutine uses the instance.
	running bool
	// depth is the number of calls that have started and not ended.
	depth int
	// level selects the functions that the running goroutine can call.
	level int
	// waiters is the number of goroutines that wait for cond.
	waiters int
	// sleeping is the number of calls in wait.
	sleeping int
	// wake interrupts wait.
	wake chan struct{}
}

func newGate() *gate {
	g := &gate{wake: make(chan struct{}, 1)}
	g.cond.L = &g.mu

	return g
}

// enter waits until a call can start, and returns its depth.
func (g *gate) enter() int {
	g.mu.Lock()
	defer g.mu.Unlock()

	for g.running {
		g.block()
	}

	g.running = true
	g.depth++
	g.level = g.depth

	return g.depth
}

// leave ends the call that enter started.
func (g *gate) leave() {
	g.mu.Lock()
	defer g.mu.Unlock()

	g.running = false
	g.depth--

	if g.waiters > 0 {
		g.cond.Broadcast()
	}

	if g.sleeping > 0 {
		select {
		case g.wake <- struct{}{}:
		default:
		}
	}
}

// release lets other calls start while the current one waits. It returns the depth
// for resume.
func (g *gate) release() int {
	g.mu.Lock()
	defer g.mu.Unlock()

	g.running = false

	if g.waiters > 0 {
		g.cond.Broadcast()
	}

	return g.depth
}

// resume continues the call that was released, when all later calls have ended.
func (g *gate) resume(depth, level int) {
	g.mu.Lock()
	defer g.mu.Unlock()

	for g.running || g.depth != depth {
		g.block()
	}

	g.running = true
	g.level = level
}

func (g *gate) block() {
	g.waiters++
	g.cond.Wait()
	g.waiters--
}

// sleep is the implementation of nanosleep for the WASM instance.
func (g *gate) sleep(ns int64) {
	depth := g.release()
	defer g.resume(depth, depth)

	time.Sleep(time.Duration(ns))
}

// wait returns after the given time, when another call has ended or when done is
// closed.
func (g *gate) wait(duration time.Duration, done <-chan struct{}) {
	g.addSleeping(1)

	depth := g.release()
	defer func() {
		g.resume(depth, depth)
		g.addSleeping(-1)
	}()

	timer := time.NewTimer(duration)
	defer timer.Stop()

	select {
	case <-g.wake:
	case <-timer.C:
	case <-done:
	}
}

func (g *gate) addSleeping(n int) {
	g.mu.Lock()
	g.sleeping += n
	g.mu.Unlock()
}

// hostWait is the host function that the WASM module calls to wait for work.
func (r *Runtime) hostWait(_ context.Context, ms uint32) {
	var done <-chan struct{}
	// Without this option the script goes on when the context is done.
	if r.option.CloseOnContextDone {
		done = r.option.Context.Done()
	}

	r.gate.wait(time.Duration(ms)*time.Millisecond, done)
}

// begin waits until the goroutine can use the WASM instance. It panics when the
// runtime is not usable. Only exec and the functions that end in Held can be used
// until end is called.
func (r *Runtime) begin() {
	if !r.tryBegin() {
		panic(*r.failure.Load())
	}
}

// tryBegin is like begin, but returns false when the runtime is not usable.
func (r *Runtime) tryBegin() bool {
	depth := r.gate.enter()

	if r.failure.Load() != nil {
		r.gate.leave()

		return false
	}

	// The execution time limit applies to the outermost call.
	if depth == 1 && r.deadlinePtr != 0 {
		r.mem.mem.WriteUint64Le(r.deadlinePtr, 0)
	}

	return true
}

func (r *Runtime) end() {
	defer r.gate.leave()

	r.freeUnreachableHeld()
}

// hold waits until no other goroutine uses the WASM instance, which can move its
// memory. It returns the function that ends the access.
func (m *Mem) hold() func() {
	m.gate.enter()

	return m.gate.leave
}
