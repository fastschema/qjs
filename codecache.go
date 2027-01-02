package qjs

import (
	"bytes"
	"container/list"
	"hash/maphash"
	"strings"
	"sync"
)

// Runtimes often run the same code. The first one checks or compiles it, and the others use the
// bytecode of the first one: it stays in the memory of Go, and QuickJS reads each function from
// it when a script calls the function for the first time.

const (
	// maxCacheSize is the size of the code that stays in memory when no runtime uses it.
	maxCacheSize = 64 << 20
	// seenSize is the number of source codes that the cache remembers to find those that are
	// used again.
	seenSize = 4096
)

// sharedCode is bytecode without errors. Nothing changes it.
type sharedCode struct {
	bytecode []byte
	// file, flags and source are what was compiled. They are empty when the application has
	// compiled the bytecode.
	file   string
	flags  uint64
	source string
	// hash is the hash of the source code, or of the bytecode if there is no source code.
	hash uint64
}

func newSharedBytecode(bytecode []byte) *sharedCode {
	return &sharedCode{bytecode: bytecode, hash: maphash.Bytes(hashSeed, bytecode)}
}

func newSharedSource(file string, flags uint64, source string) *sharedCode {
	var hash maphash.Hash

	hash.SetSeed(hashSeed)

	_, _ = hash.WriteString(file)
	_ = hash.WriteByte(byte(flags))
	_, _ = hash.WriteString(source)

	return &sharedCode{file: file, flags: flags, source: source, hash: hash.Sum64()}
}

func (c *sharedCode) size() int { return len(c.bytecode) + len(c.source) }

// is returns true if both are the same code. Other has no bytecode if it has source code.
func (c *sharedCode) is(other *sharedCode) bool {
	if c.file != other.file || c.flags != other.flags || c.source != other.source {
		return false
	}

	return other.source != "" || bytes.Equal(c.bytecode, other.bytecode)
}

// codeCache contains the shared code of all runtimes.
type codeCache struct {
	mu      sync.Mutex
	entries map[uint64]*list.Element
	// recent starts with the code that was used last.
	recent *list.List
	size   int
	seen   [seenSize]uint64
}

var (
	hashSeed = maphash.MakeSeed()
	codes    = newCodeCache()
)

func newCodeCache() *codeCache {
	return &codeCache{entries: map[uint64]*list.Element{}, recent: list.New()}
}

// find returns the shared code that is the same as code, or nil. Again is true if find was
// called for the same code before.
func (c *codeCache) find(code *sharedCode) (shared *sharedCode, again bool) {
	c.mu.Lock()

	if element := c.entries[code.hash]; element != nil {
		c.recent.MoveToFront(element)

		shared, _ = element.Value.(*sharedCode)
	}

	seen := &c.seen[code.hash%seenSize]
	again = *seen == code.hash
	*seen = code.hash

	c.mu.Unlock()

	// Large code takes time to compare.
	if shared != nil && !shared.is(code) {
		return nil, false
	}

	return shared, again
}

func (c *codeCache) add(code *sharedCode) {
	if code.size() > maxCacheSize/4 {
		return
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	if c.entries[code.hash] != nil {
		return
	}

	c.entries[code.hash] = c.recent.PushFront(code)
	c.size += code.size()

	for c.size > maxCacheSize {
		oldest, _ := c.recent.Remove(c.recent.Back()).(*sharedCode)
		c.size -= oldest.size()

		delete(c.entries, oldest.hash)
	}
}

const (
	// compileFlags are the flags that change the bytecode of shared source code.
	compileFlags = JsEvalTypeModule | JsEvalFlagStrict
	sharedFlags  = compileFlags | JsEvalFlagExports
)

// useCache finds out if the cache has the code. It must be called before Handle.
func (o *EvalOption) useCache() {
	switch {
	case len(o.bytecode) != 0:
		o.shared, _ = codes.find(newSharedBytecode(o.bytecode))
		if o.shared == nil {
			// The application can change its slice at any time.
			o.bytecode = bytes.Clone(o.bytecode)
			o.unshared = newSharedBytecode(o.bytecode)
		}
	case o.hasCode && o.code != "" && o.flags&^sharedFlags == 0:
		var again bool

		code := newSharedSource(o.file, o.flags&compileFlags, o.code)
		// Most scripts that run only once are not worth the time to write their bytecode.
		if o.shared, again = codes.find(code); o.shared == nil && again {
			o.unshared = code
		}
	}
}

// updateCache adds the code to the cache if this evaluation has checked or compiled it. It must
// be called between begin and end, before the option of QuickJS is freed.
func (o *EvalOption) updateCache(option uint64) {
	r := o.c.runtime
	if o.unshared == nil {
		return
	}

	// See QJSEvalResult in csrc/qjs.h.
	const checked, address, size = 4, 8, 12

	result := uint32(option)
	word := func(offset uint32) uint32 {
		value, _ := r.mem.mem.ReadUint32(result + offset)

		return value
	}

	if word(checked) == 0 {
		return
	}

	if o.unshared.source != "" {
		bytecode, ok := r.mem.mem.Read(word(address), word(size))
		if !ok {
			return
		}

		o.unshared.bytecode = bytes.Clone(bytecode)
		// The code can be a small part of a large string.
		o.unshared.source = strings.Clone(o.unshared.source)
	}

	codes.add(o.unshared)
}
