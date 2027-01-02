//go:build ((linux || darwin || windows) && (amd64 || arm64)) || (linux && arm)

package qjs

import (
	"bytes"
	"container/list"
	"encoding/binary"
	"hash/maphash"
	"math"
	"math/bits"
	"math/rand/v2"
	"sync"
	"sync/atomic"
	"time"
	"unsafe"
)

// Applications often prepare each runtime in the same way: they add functions and run the code of some
// libraries. What QuickJS does only depends on the calls that it gets, unless a script uses something from
// outside, like the time. So after the same calls, the same evaluation leaves the same memory, and a copy
// of that memory replaces the evaluation.

// history identifies all calls that a runtime has got. It is used while the gate is held.
type history struct {
	// stopped is true when the memory can depend on anything else, or when there were too many calls.
	stopped atomic.Bool
	a, b    uint64
	calls   int
	// keys is the number of keys of maps that were put in order.
	keys atomic.Int64
}

// historyKey identifies a history that ends with an evaluation.
type historyKey struct{ a, b uint64 }

// maxHistory is the number of calls after which a runtime is not expected to be still prepared.
const maxHistory = 2000

// maxOrderedKeys is the number of keys of maps after which a runtime is expected to get data instead of
// settings. To put them in order takes longer than the rest of the conversion.
const maxOrderedKeys = 200

var (
	historySeed = maphash.MakeSeed()
	secretA     = rand.Uint64() | 1 //nolint:gosec // Not a secret key.
	secretB     = rand.Uint64() | 1 //nolint:gosec // Not a secret key.
)

func (h *history) add(word uint64) {
	high, low := bits.Mul64(h.a^word^secretB, secretA)
	h.a = high ^ low
	high, low = bits.Mul64(h.b+word^secretA, secretB)
	h.b = high ^ low + h.a
}

func (h *history) addText(text string) {
	h.add(uint64(len(text)))
	h.add(maphash.String(historySeed, text))
}

// start is called when the runtime has been created.
func (h *history) start(option *Option) {
	h.stopped.Store(false)

	for _, limit := range []int{option.MemoryLimit, option.MaxStackSize, option.MaxExecutionTime, option.GCThreshold} {
		h.add(uint64(limit))
	}

	if option.DisableJIT {
		h.add(1)
	}
}

// addCall is called before each call into QuickJS.
func (r *Runtime) addCall(function imageFunction, args []uint64) {
	h := &r.history
	if h.calls++; h.calls > maxHistory {
		r.stopHistory()

		return
	}

	h.add(uint64(function.address))

	for _, arg := range args {
		r.addWord(arg)
	}
}

// addWord adds an argument, or the result of a call. Results can be addresses that Go uses later, so they
// must be the same in a copy.
func (r *Runtime) addWord(word uint64) {
	if position, ok := r.registry.position(word); ok {
		// The IDs are random.
		r.history.add(1)

		word = uint64(position)<<1 | word&1
	}

	r.history.add(word)
}

// addData is called when Go writes data to the memory for the next call.
func (r *Runtime) addData(data string) {
	if !r.history.stopped.Load() {
		r.history.addText(data)
	}
}

// addPacked is addData for packed values, which can have IDs in them.
func (r *Runtime) addPacked(data []byte) {
	if r.history.stopped.Load() {
		return
	}

	r.history.add(uint64(len(data)))
	r.registry.eachWord(data, func(word uint64, position int) {
		if position >= 0 {
			word = uint64(position)<<1 | word&1

			r.history.add(1)
		}

		r.history.add(word)
	})
}

// needsOrder returns true if the map must be converted in the order of its keys, so that other runtimes that
// get the same map do the same.
func (r *Runtime) needsOrder(keys int) bool {
	if r.history.stopped.Load() {
		return false
	}

	if r.history.keys.Add(int64(keys)) > maxOrderedKeys {
		r.stopHistory()

		return false
	}

	return true
}

func (r *Runtime) stopHistory() {
	r.history.stopped.Store(true)
	r.registry.forgetPositions()
}

// evaluation is what is known about one evaluation after the same calls.
type evaluation struct {
	key   historyKey
	first *evaluated
	ready *evaluated
	// fastest is the time of the fastest evaluation. The others could have waited for something.
	fastest time.Duration
	// runs is the number of evaluations that were seen. It is negative after giveUp.
	runs int
	// failures is how often giveUp was called.
	failures int
	// differences is the number of copies that were not the same as the one before.
	differences int
	// element is the place in evaluationCache.recent, and stored the one in evaluationCache.stored.
	element, stored *list.Element
}

// evaluated is the memory after an evaluation.
type evaluated struct {
	data []byte
	base uint64
	size int
	// result is the raw value.
	result uint64
	// pointers has the positions of the parts of pointers in data that findPointer has found, in bytes.
	pointers []uint32
	// ids has the positions of registry IDs.
	ids []idPosition
	// kept has the words that qjs_start makes different in each runtime.
	kept [keptWords]keptWord
	// before and positions are the numbers of positions in the registry before and after the evaluation.
	// dropped has those that it has released, and added what it has registered.
	before, positions int
	dropped           []int
	added             []addedEntry
}

type idPosition struct {
	word, position uint32
	// isNumber is true if it is a JavaScript number.
	isNumber bool
}

// keptWord is a word that gets the value of another one of the same runtime. See qjs_settle in
// csrc/engine/ext.c.
type keptWord struct{ word, source uint32 }

const keptWords = 6

type addedEntry struct {
	position int
	value    any
}

// evaluations has the evaluations of all runtimes.
var evaluations = evaluationCache{entries: map[historyKey]*evaluation{}, recent: list.New(), stored: list.New()}

// copiedEvaluations is for tests.
var copiedEvaluations atomic.Int64

type evaluationCache struct {
	mu      sync.Mutex
	entries map[historyKey]*evaluation
	// recent starts with the evaluation that was used last. So does stored, which only has those with
	// memory.
	recent, stored *list.List
	size           int
}

const (
	// maxEvaluations is the number of evaluations that are remembered.
	maxEvaluations = 4096
	// maxEvaluatedSize is the size of all copies.
	maxEvaluatedSize = 32 << 20
	// minCopyTime is about the time for a copy of little memory.
	minCopyTime = 25 * time.Microsecond
	// maxDifferences is the number of copies that can be different from the one before.
	maxDifferences = 2
	// runsAfterFailure is the number of evaluations until the next copy after the first failure, and it grows
	// until there were maxFailures.
	runsAfterFailure = 20
	maxFailures      = 10
)

// get returns what is known about the evaluation, and the memory if it can be used.
func (c *evaluationCache) get(key historyKey) (*evaluation, *evaluated) {
	c.mu.Lock()
	defer c.mu.Unlock()

	known := c.entries[key]
	if known == nil {
		known = &evaluation{key: key, fastest: math.MaxInt64}
		known.element = c.recent.PushFront(known)
		c.entries[key] = known
		c.shrink()
	} else {
		c.recent.MoveToFront(known.element)

		if known.stored != nil {
			c.stored.MoveToFront(known.stored)
		}
	}

	return known, known.ready
}

func (c *evaluationCache) shrink() {
	for c.size > maxEvaluatedSize {
		oldest, _ := c.stored.Back().Value.(*evaluation)
		c.giveUp(oldest)
	}

	for len(c.entries) > maxEvaluations {
		oldest, _ := c.recent.Remove(c.recent.Back()).(*evaluation)
		c.store(oldest, nil, nil)
		delete(c.entries, oldest.key)
	}
}

// giveUp drops the memory. The code must run more often before the next copy, each time twice as often.
// Otherwise, applications with more code than fits, or with code that always gives something else, would make
// copies all the time and never use them.
func (c *evaluationCache) giveUp(known *evaluation) {
	c.store(known, nil, nil)
	known.runs = -runsAfterFailure << min(known.failures, maxFailures)
	known.failures++
	known.differences = 0
}

// store sets the memory of the evaluation.
func (c *evaluationCache) store(known *evaluation, first, ready *evaluated) {
	c.size -= known.memorySize()
	known.first, known.ready = first, ready
	c.size += known.memorySize()

	switch hasMemory := first != nil || ready != nil; {
	case hasMemory && known.stored == nil:
		known.stored = c.stored.PushFront(known)
	case !hasMemory && known.stored != nil:
		c.stored.Remove(known.stored)
		known.stored = nil
	}
}

func (e *evaluation) memorySize() (size int) {
	for _, memory := range []*evaluated{e.first, e.ready} {
		if memory != nil {
			size += len(memory.data) + 4*len(memory.pointers)
		}
	}

	return size
}

// evaluateOnce runs the code, or makes the runtime a copy of one that has run it after the same calls. It
// must be called between begin and end.
func (o *EvalOption) evaluateOnce(name string) (raw uint64, exception *Value) {
	r := o.c.runtime
	h := &r.history

	isDone := r.option.CloseOnContextDone && r.option.Context.Err() != nil
	if h.stopped.Load() || r.instance.active != 0 || isDone {
		return o.evaluateHeld(name)
	}

	h.addText(name)
	o.addTo(h)

	key := historyKey{h.a, h.b}
	known, ready := evaluations.get(key)

	if ready != nil && ready.copyTo(r) {
		copiedEvaluations.Add(1)
		h.addEvaluation(key, true)

		return ready.result, nil
	}

	registered := r.registry.positions()
	start := preciseTime()
	raw, exception = o.evaluateHeld(name)
	took := preciseTime() - start

	if exception != nil || h.stopped.Load() {
		return raw, exception
	}

	isSettled := ready == nil && evaluations.learn(known, took, o.shared != nil, r.copyTime(),
		func() (*evaluated, bool) { return r.evaluated(raw, registered) })

	h.addEvaluation(key, isSettled)

	return raw, nil
}

// addEvaluation adds the evaluation after key. Its calls are not a part of the history, because a copy does
// not need them. But QuickJS uses other memory for the next objects after QJS_Settle, which all copies have
// behind them. Go can have the addresses of these objects, so the history must be another one.
func (h *history) addEvaluation(key historyKey, isSettled bool) {
	h.a, h.b = key.a, key.b

	if isSettled {
		h.add(1)
	} else {
		h.add(2)
	}
}

// copyTime returns about the time for a copy.
func (r *Runtime) copyTime() time.Duration {
	const bytesPerNanosecond = 30

	used, _ := r.instance.usedMemory()

	return minCopyTime + time.Duration(len(used)/bytesPerNanosecond)
}

// addTo adds the evaluation to the history.
func (o *EvalOption) addTo(h *history) {
	h.addText(o.file)
	h.add(o.flags)

	switch {
	case o.shared != nil:
		// QuickJS reads the functions from this memory later.
		h.add(3)
		h.add(uint64(uintptr(unsafe.Pointer(o.shared))))
	case o.unshared != nil:
		h.add(4)
		h.add(o.unshared.hash)
	case o.bytecode != nil:
		h.add(5)
		h.addText(unsafe.String(unsafe.SliceData(o.bytecode), len(o.bytecode)))
	default:
		h.add(6)
		h.addText(o.code)
	}
}

// learn is called after an evaluation. Only code that is used again is worth a copy. Read returns nil if the
// memory can not be used for a copy, and true if it was settled. Learn returns true in the same case.
func (c *evaluationCache) learn(
	known *evaluation, took time.Duration, isShared bool, copyTime time.Duration, read func() (*evaluated, bool),
) bool {
	c.mu.Lock()
	defer c.mu.Unlock()

	if known.ready != nil || c.entries[known.key] != known {
		return false
	}

	if known.fastest = min(known.fastest, took); known.fastest < copyTime {
		c.store(known, nil, nil)

		return false
	}

	if known.runs++; known.runs < 1 || known.runs == 1 && !isShared {
		return false
	}

	current, isSettled := read()

	switch {
	case current == nil:
		c.giveUp(known)
	case known.first == nil:
		c.store(known, current, nil)
	case byte(known.first.base>>baseShift) == byte(current.base>>baseShift):
		// Pointers are only known if they differ from all other data in this byte, see findPointer.
	case current.compare(known.first):
		c.store(known, nil, current)
	case known.differences < maxDifferences:
		known.differences++
		c.store(known, current, nil)
	default:
		c.giveUp(known)
	}

	c.shrink()

	return isSettled
}

// evaluated returns a copy of the memory, or nil if it can not be used for other runtimes. It returns true if
// the memory was settled.
func (r *Runtime) evaluated(raw uint64, registered []bool) (e *evaluated, isSettled bool) {
	inst := r.instance
	if inst.memory.exposed {
		return nil, false
	}

	e = &evaluated{size: len(inst.memory.data), base: inst.region.address(), result: raw, before: len(registered)}

	// This frees all machine code, and gives the addresses of keptWords pairs of words.
	if r.exec("QJS_Settle", r.context.handle.raw) == 0 {
		return nil, true
	}

	used, ok := inst.usedMemory()
	if !ok {
		return nil, true
	}

	for i := range e.kept {
		e.kept[i] = keptWord{
			word:   uint32((inst.control.args[1+2*i] - e.base - stateOffset) / wordSize),
			source: uint32((inst.control.args[2+2*i] - e.base - stateOffset) / wordSize),
		}
	}

	var other bool
	if e.positions, e.dropped, e.added, other = r.registry.changes(registered); other {
		return nil, true
	}

	e.data = bytes.Clone(used)
	// The other runtime that is compared with this one needs another address.
	inst.dropRegion = true
	e.ids = r.registry.findIDs(e.data)

	return e, true
}

// compare returns false if the other runtime differs in more than what is known.
func (e *evaluated) compare(other *evaluated) bool {
	if len(e.data) != len(other.data) || e.size != other.size || e.result != other.result || e.kept != other.kept ||
		e.before != other.before || e.positions != other.positions || len(e.ids) != len(other.ids) ||
		len(e.added) != len(other.added) || len(e.dropped) != len(other.dropped) {
		return false
	}

	known := map[int]bool{}

	for _, kept := range e.kept {
		// If both runtimes have started at the same time, nobody can see what the code has made of it.
		if source := int(kept.source) * wordSize; word(e.data, source) == word(other.data, source) {
			return false
		}

		known[int(kept.word)] = true
	}

	for i, id := range e.ids {
		if id != other.ids[i] {
			return false
		}

		known[int(id.word)] = true
	}

	for i, added := range e.added {
		if added != other.added[i] {
			return false
		}
	}

	for i, position := range e.dropped {
		if position != other.dropped[i] {
			return false
		}
	}

	return e.findPointers(other, known)
}

// findPointers finds the pointers into the region by comparing the memory with the one of another region.
// Pointers in bytecode can be at any position. It returns false if anything else differs, except for the
// words that are known.
func (e *evaluated) findPointers(other *evaluated, known map[int]bool) bool {
	for at := 0; at < len(e.data); {
		if at%wordSize == 0 && (known[at/wordSize] || word(e.data, at) == word(other.data, at)) {
			at += wordSize

			continue
		}

		if e.data[at] == other.data[at] {
			at++

			continue
		}

		size := e.findPointer(other, at)
		if size == 0 {
			return false
		}

		at += size
	}

	return true
}

func word(data []byte, at int) uint64 { return binary.LittleEndian.Uint64(data[at:]) }

// copyTo replaces the memory of the runtime by a copy. It returns false if that is not possible.
func (e *evaluated) copyTo(r *Runtime) bool {
	inst := r.instance

	used, ok := inst.usedMemory()
	if !ok || inst.memory.exposed || len(inst.memory.data) > e.size {
		return false
	}

	if more := e.size - len(inst.memory.data); more > 0 && inst.grow(uint64(len(inst.memory.data)), uint64(more)) == 0 {
		return false
	}

	// Another goroutine can just have registered something that it has not given to QuickJS yet.
	ids, ok := r.registry.replay(e)
	if !ok {
		return false
	}

	memory := inst.memory.data[stateOffset:]
	words := unsafe.Slice((*uint64)(unsafe.Pointer(&memory[0])), len(e.data)/wordSize)

	var kept [keptWords]uint64
	for i := range kept {
		kept[i] = words[e.kept[i].source]
	}

	// Memory that was never used must have zeros.
	clear(used[min(copy(memory, e.data), len(used)):])

	e.movePointers(memory, inst.region.address())

	for i, value := range kept {
		words[e.kept[i].word] = value
	}

	for _, id := range e.ids {
		value := ids[id.position]
		if id.isNumber {
			value = math.Float64bits(float64(value))
		}

		words[id.word] = value
	}

	return true
}

// changes returns the number of positions, and what has changed since positions was called. Other is true
// if there is an entry that only this runtime can use.
func (r *ProxyRegistry) changes(before []bool) (positions int, dropped []int, added []addedEntry, other bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()

	for i, id := range r.order {
		entry, used := r.proxies[id]

		switch {
		case i < len(before):
			if before[i] && !used {
				dropped = append(dropped, i)
			}
		case used:
			if _, isCode := entry.(*sharedCode); !isCode {
				return 0, nil, nil, true
			}

			added = append(added, addedEntry{i, entry})
		}
	}

	return len(r.order), dropped, added, false
}

// eachWord calls fn for each word of the data, with the position of the ID that it is, or -1.
func (r *ProxyRegistry) eachWord(data []byte, fn func(word uint64, position int)) {
	r.mu.RLock()
	defer r.mu.RUnlock()

	for i := range len(data) / wordSize {
		word := binary.LittleEndian.Uint64(data[i*wordSize:])

		if word > math.MaxUint32 && word <= maxProxyID {
			if position, ok := r.known[word]; ok {
				fn(word, position)

				continue
			}
		}

		fn(word, -1)
	}
}

// findIDs finds the IDs in a copy of the memory of a runtime. Nothing else uses the copy, and the race detector
// would need seconds for it.
//
//go:norace
func (r *ProxyRegistry) findIDs(data []byte) (found []idPosition) {
	r.mu.RLock()
	defer r.mu.RUnlock()

	for i := range len(data) / wordSize {
		word := binary.LittleEndian.Uint64(data[i*wordSize:])
		if word <= math.MaxUint32 {
			continue
		}

		isNumber := word > maxProxyID
		if isNumber {
			number := math.Float64frombits(word)
			if !(number > math.MaxUint32 && number <= maxProxyID) {
				continue
			}

			word = uint64(number)
		}

		if position, ok := r.known[word]; ok {
			found = append(found, idPosition{word: uint32(i), position: uint32(position), isNumber: isNumber})
		}
	}

	return found
}

// replay makes the changes of an evaluation and returns the IDs. It returns false if the registry has not the
// same number of positions as the one before the evaluation, or none because the history was stopped.
func (r *ProxyRegistry) replay(e *evaluated) ([]uint64, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()

	if r.known == nil || len(r.order) != e.before {
		return nil, false
	}

	added := e.added

	for position := len(r.order); position < e.positions; position++ {
		id := r.newID(0)

		if len(added) > 0 && added[0].position == position {
			r.proxies[id] = added[0].value
			added = added[1:]
		}
	}

	for _, position := range e.dropped {
		delete(r.proxies, r.order[position])
	}

	return r.order, true
}
