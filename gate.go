package qjs

import (
	"sync"
	"sync/atomic"
	"time"
)

// gate lets several goroutines use one instance.
//
// An instance can only run one call at a time, but calls can be nested: while a
// call waits for a Go function, or sleeps, other calls can start. They must end
// before the waiting call goes on, because all of them share one stack.
type gate struct {
	// running is true while C code runs or while a goroutine uses the instance.
	running atomic.Bool
	// depth is the number of calls that have started and not ended. Only the goroutine that
	// has set running uses it.
	depth int

	// waiters is the number of goroutines that wait for cond, or are about to. It changes only
	// while mu is locked.
	waiters atomic.Int32
	mu      sync.Mutex
	cond    sync.Cond

	// sleeping is the number of calls in wait.
	sleeping atomic.Int32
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
	if !g.running.CompareAndSwap(false, true) {
		g.block(-1)
	}

	g.depth++

	return g.depth
}

// leave ends the call that enter started.
func (g *gate) leave() {
	g.depth--
	g.open()

	if g.sleeping.Load() > 0 {
		select {
		case g.wake <- struct{}{}:
		default:
		}
	}
}

// release lets other calls start while the current one waits. It returns the depth
// for resume.
func (g *gate) release() int {
	depth := g.depth
	g.open()

	return depth
}

// resume continues the call that was released, when all later calls have ended.
func (g *gate) resume(depth int) {
	if g.running.CompareAndSwap(false, true) {
		if g.depth == depth {
			return
		}

		g.open()
	}

	g.block(depth)
}

// open lets another goroutine set running. A goroutine that has become a waiter before running
// is false is woken up. One that becomes a waiter later sees that running is false.
func (g *gate) open() {
	g.running.Store(false)

	if g.waiters.Load() > 0 {
		g.mu.Lock()
		g.cond.Broadcast()
		g.mu.Unlock()
	}
}

// block waits until it can set running and the depth is the given one. Any depth is right if it
// is negative.
func (g *gate) block(depth int) {
	g.mu.Lock()
	defer g.mu.Unlock()

	g.waiters.Add(1)
	defer g.waiters.Add(-1)

	for {
		if g.running.CompareAndSwap(false, true) {
			if depth < 0 || g.depth == depth {
				return
			}

			// The goroutines that could not set running in the meantime wait for mu, or will
			// be woken up by the call that changes the depth.
			g.running.Store(false)
		}

		g.cond.Wait()
	}
}

// sleep is the implementation of nanosleep for the instance.
func (g *gate) sleep(ns int64) {
	depth := g.release()
	defer g.resume(depth)

	time.Sleep(time.Duration(ns))
}

// wait returns after the given time, when another call has ended or when done is
// closed.
func (g *gate) wait(duration time.Duration, done <-chan struct{}) {
	g.sleeping.Add(1)

	depth := g.release()
	defer func() {
		g.resume(depth)
		g.sleeping.Add(-1)
	}()

	timer := time.NewTimer(duration)
	defer timer.Stop()

	select {
	case <-g.wake:
	case <-timer.C:
	case <-done:
	}
}

// hostWait is the host function that QuickJS calls to wait for work.
func (r *Runtime) hostWait(ms uint32) {
	var done <-chan struct{}
	// Without this option the script goes on when the context is done.
	if r.option.CloseOnContextDone {
		done = r.option.Context.Done()
	}

	r.gate.wait(time.Duration(ms)*time.Millisecond, done)
}

// begin waits until the goroutine can use the instance. It panics when the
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
		r.mem.mem.WriteUint64(r.deadlinePtr, 0)
	}

	return true
}

func (r *Runtime) end() {
	if r.gate.depth == 1 {
		r.calls.reset()
	}

	if !r.unreachable.exists.Load() {
		r.gate.leave()

		return
	}

	defer r.gate.leave()

	r.freeUnreachableHeld()
}

// hold waits until no other goroutine uses the instance, which can move its
// memory. It returns the function that ends the access.
func (m *Mem) hold() func() {
	m.gate.enter()

	return m.gate.leave
}
