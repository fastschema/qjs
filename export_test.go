package qjs

// RegistryLen returns the number of Go values that scripts can use.
func (r *Runtime) RegistryLen() int {
	return r.registry.Len()
}

// IsShared returns true if other runtimes can use the bytecode without a check.
func IsShared(bytecode []byte) bool {
	shared, _ := codes.find(newSharedBytecode(bytecode))

	return shared != nil
}

// IsSharedSource returns true if other runtimes do not have to compile the source code.
func IsSharedSource(file, source string) bool {
	codes.mu.Lock()
	defer codes.mu.Unlock()

	return codes.entries[newSharedSource(file, JsEvalFlagStrict, source).hash] != nil
}

// CacheSizes adds code of the given sizes to a new cache. It returns which code is still there,
// and the size of the cache.
func CacheSizes(sizes ...int) (kept []bool, size int) {
	cache := newCodeCache()
	code := make([]*sharedCode, len(sizes))

	for i, size := range sizes {
		code[i] = newSharedBytecode(make([]byte, size))
		cache.add(code[i])
	}

	for _, added := range code {
		found, _ := cache.find(added)
		kept = append(kept, found != nil)
	}

	return kept, cache.size
}

// CopiedEvaluations returns how many evaluations were replaced by a copy of their result.
func CopiedEvaluations() int64 { return copiedEvaluations.Load() }
