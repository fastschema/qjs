package qjs

// RegistryLen returns the number of Go values that scripts can use.
func (r *Runtime) RegistryLen() int {
	return r.registry.Len()
}

// RestoreMemory returns memory with the given content after a snapshot of state was
// restored in it. The state starts at offset.
func RestoreMemory(state, memory []byte, offset uint32) []byte {
	s := &Snapshot{offset: offset, size: uint32(len(state))}
	s.copyMemory(state)

	restored := make([]byte, len(state))
	copy(restored, memory)
	s.restore(restored, uint32(len(memory)))

	return restored
}
