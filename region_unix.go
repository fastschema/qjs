//go:build ((linux || darwin) && (amd64 || arm64)) || (linux && arm)

package qjs

import (
	"fmt"
	"syscall"
	"time"
	"unsafe"
)

const protReadWrite = syscall.PROT_READ | syscall.PROT_WRITE

var processStart = time.Now()

// wallTime returns the nanoseconds since 1970.
func wallTime() int64 { return time.Now().UnixNano() }

// preciseTime returns the time since the start of the process.
func preciseTime() time.Duration { return time.Since(processStart) }

// mapAddress maps memory at the address if it is free, or else at another one.
func mapAddress(address uintptr, size, protection int) ([]byte, error) {
	const flags = syscall.MAP_PRIVATE | syscall.MAP_ANON | mapNoReserve

	result, _, failure := syscall.Syscall6(
		mmapCall, address, uintptr(size), uintptr(protection), flags, ^uintptr(0), 0)
	if failure != 0 {
		return nil, fmt.Errorf("mmap: %w", failure)
	}

	return bytesAt(result, size), nil
}

func protect(memory []byte, protection int) error {
	if err := syscall.Mprotect(memory, protection); err != nil {
		return fmt.Errorf("mprotect: %w", err)
	}

	return nil
}

func unmap(memory []byte) {
	address := uintptr(unsafe.Pointer(&memory[0]))
	// Nothing can be done after an error.
	_, _, _ = syscall.Syscall(syscall.SYS_MUNMAP, address, uintptr(len(memory)), 0) //nolint:dogsled
}

// reserveAddress reserves address space, at the given address if possible.
func reserveAddress(address uintptr, size int) ([]byte, error) {
	return mapAddress(address, size, syscall.PROT_NONE)
}

func (r *region) commit(start, end int) error { return protect(r.data[start:end], protReadWrite) }

// commitCode is like commit, but the memory can also be executed.
func (r *region) commitCode(start, end int) error {
	return protect(r.data[start:end], protReadWrite|syscall.PROT_EXEC)
}

// mapCode returns a copy of the code that can be executed. Prepare can change it before.
func mapCode(code []byte, prepare func([]byte)) ([]byte, error) {
	memory, err := mapAddress(0, len(code), protReadWrite)
	if err != nil {
		return nil, err
	}

	copy(memory, code)
	prepare(memory)

	if err = protect(memory, syscall.PROT_READ|syscall.PROT_EXEC); err != nil {
		unmap(memory)

		return nil, err
	}

	return memory, nil
}

func systemErrorNumber(error) int64 { return 0 }
