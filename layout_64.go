//go:build (linux || darwin || windows) && (amd64 || arm64)

package qjs

import (
	"encoding/binary"
	"math/rand/v2"
	"unsafe"
)

const (
	// regionSize is the size and the alignment of a region.
	regionSize = 4 << 30
	maxRegion  = regionSize
	// stackEnd must match csrc/state.h.
	stackEnd = 16 << 20
	// codeSpace is the size of the end of the region, which holds the machine code that the
	// instance makes. It also is the most that an instance can have.
	codeSpace = 64 << 20
)

// pointer is a pointer in the memory of an instance.
type pointer = uint64

const (
	pointerSize = 8
	// baseShift is the number of bits of a pointer that are the same in all regions.
	baseShift = 32
)

func regionSizeFor(_ int) int { return regionSize }

// reserveRegion reserves a region. Its address is random, so that it can not be guessed.
func reserveRegion(size int) (region, error) {
	const (
		first, last = 0x4000, 0x7000
		tries       = 8
	)

	for range tries {
		address := uintptr(first+rand.IntN(last-first)) * regionSize //nolint:gosec // Not a secret key.

		memory, err := reserveAddress(address, size)
		if err != nil {
			continue
		}

		if uintptr(unsafe.Pointer(&memory[0]))%regionSize == 0 {
			return region{data: memory, reserved: memory}, nil
		}

		unmap(memory)
	}

	// The address space can be smaller.
	memory, err := reserveAddress(0, size+regionSize)
	if err != nil {
		return region{}, err
	}

	start := -uintptr(unsafe.Pointer(&memory[0])) % regionSize

	return region{data: memory[start : start+uintptr(size)], reserved: memory}, nil
}

// findPointer adds the pointer at the position, where the memory of the other runtime differs. It returns
// the number of bytes to go on, or 0 if the difference is something else. Only the upper half of a pointer
// differs, because the addresses of regions are multiples of their size.
func (e *evaluated) findPointer(other *evaluated, at int) int {
	half, otherHalf := uint32(e.base>>baseShift), uint32(other.base>>baseShift)

	switch {
	case at+4 <= len(e.data) && binary.LittleEndian.Uint32(e.data[at:]) == half &&
		binary.LittleEndian.Uint32(other.data[at:]) == otherHalf:
		e.pointers = append(e.pointers, uint32(at))

		return 4
	case e.data[at] == byte(half>>8) && other.data[at] == byte(otherHalf>>8):
		// This is a part of a struct that nothing uses. There was a pointer in the same memory before,
		// and only its last bytes are left. All pointers also differ in the byte before this one.
		return 1
	default:
		return 0
	}
}

// movePointers changes the pointers in a copy of the memory for a region with this address.
func (e *evaluated) movePointers(memory []byte, base uint64) {
	half := uint32(base >> baseShift)
	for _, position := range e.pointers {
		binary.LittleEndian.PutUint32(memory[position:], half)
	}
}
