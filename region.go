//go:build ((linux || darwin || windows) && (amd64 || arm64)) || (linux && arm)

package qjs

import "unsafe"

// region is address space for the memory of an instance. It can only be used after commit.
type region struct {
	data []byte
	// reserved is what must be released. It can be larger than data.
	reserved []byte
	// code is the memory for machine code if it is not a part of data, see code_darwin_arm64.go.
	code []byte
}

func (r *region) release() {
	unmap(r.reserved)

	if r.code != nil {
		unmap(r.code)
	}
}

// hugePage is the size of a huge page.
const hugePage = 2 << 20

// commitHuge makes the memory from start to end usable, with huge pages from the offset first on, a multiple
// of hugePage. A huge page needs all of its memory to be usable, so more than end can be, up to limit.
func (r *region) commitHuge(start, end, first, limit int, commit func(start, end int) error) error {
	if !hasHugePages || end <= first {
		return commit(start, end)
	}

	whole := min((end+hugePage-1)&^(hugePage-1), limit)
	if err := commit(start, whole); err != nil {
		return err
	}

	r.preferHuge(max(start&^(hugePage-1), first), whole)

	return nil
}

// bytesAt returns memory that Go does not manage, so its address never changes.
func bytesAt(address uintptr, size int) []byte {
	return unsafe.Slice((*byte)(*(*unsafe.Pointer)(unsafe.Pointer(&address))), size)
}
