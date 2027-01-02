//go:build linux

package qjs

import (
	"math/rand/v2"
	"syscall"
	"unsafe"
)

const (
	// regionAlignment and stackEnd must match csrc/state.h. The alignment is larger than the stack.
	regionAlignment = 16 << 20
	stackEnd        = 6 << 20
	// codeSpace is 0 because there is no JIT for ARM with 32 bits.
	codeSpace = 0

	// A process has an address space of 2 to 4 GiB, which all runtimes and the memory of Go share. So a region
	// is only as large as MemoryLimit needs.
	defaultRegion = 64 << 20
	maxRegion     = 512 << 20
)

// pointer is a pointer in the memory of an instance.
type pointer = uint32

const (
	pointerSize = 4
	// baseShift is the number of bits of a pointer that are the same in all regions, see regionAlignment.
	baseShift = 24
	mmapCall  = syscall.SYS_MMAP2
)

// regionSizeFor returns the size of the region for a runtime with this MemoryLimit.
func regionSizeFor(limit int) int {
	if limit <= 0 {
		return defaultRegion
	}

	if limit >= maxRegion/2 {
		return maxRegion
	}

	// Free memory between blocks in use does not count for the limit.
	size := startSize + limit + limit/4

	return min((size+regionAlignment-1)&^(regionAlignment-1), maxRegion)
}

// reserveRegion reserves a region at a random address, or where there is enough space if that one is in use.
// The address must not always be the same, see findPointer.
func reserveRegion(size int) (region, error) {
	// All systems have addresses up to 2 GiB. Multiples of the size leave no small gaps.
	const first, last = 256 << 20, 2048 << 20

	address := uintptr(first + rand.IntN((last-first)/size)*size) //nolint:gosec // Not a secret key.

	memory, err := reserveAddress(address, size)
	if err != nil {
		return region{}, err
	}

	if uintptr(unsafe.Pointer(&memory[0]))%regionAlignment == 0 {
		return region{data: memory, reserved: memory}, nil
	}

	unmap(memory)

	if memory, err = reserveAddress(0, size+regionAlignment); err != nil {
		return region{}, err
	}

	// Other regions need the address space before and after this one.
	start := int(-uintptr(unsafe.Pointer(&memory[0])) % regionAlignment)
	if start > 0 {
		unmap(memory[:start])
	}

	unmap(memory[start+size:])

	memory = memory[start : start+size : start+size]

	return region{data: memory, reserved: memory}, nil
}

// findPointer adds the pointer at the position, where the memory of the other runtime differs. It returns
// the number of bytes to go on, or 0 if the difference is something else. Only the last byte of a pointer
// differs, because the addresses of regions are multiples of regionAlignment.
func (e *evaluated) findPointer(other *evaluated, at int) int {
	offset := e.data[at] - byte(e.base>>baseShift)
	if int(offset) > e.size>>baseShift || offset != other.data[at]-byte(other.base>>baseShift) {
		return 0
	}

	e.pointers = append(e.pointers, uint32(at))

	return 1
}

// movePointers changes the pointers in a copy of the memory for a region with this address.
func (e *evaluated) movePointers(memory []byte, base uint64) {
	distance := byte(base>>baseShift) - byte(e.base>>baseShift)
	for _, position := range e.pointers {
		memory[position] += distance
	}
}
