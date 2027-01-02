//go:build windows && (amd64 || arm64)

package qjs

import (
	"errors"
	"fmt"
	"syscall"
	"time"
	"unsafe"
)

const (
	memCommit            = 0x1000
	memReserve           = 0x2000
	memRelease           = 0x8000
	pageNoAccess         = 0x01
	pageReadWrite        = 0x04
	pageExecuteRead      = 0x20
	pageExecuteReadWrite = 0x40
)

var (
	kernel32       = syscall.NewLazyDLL("kernel32.dll")
	virtualAlloc   = kernel32.NewProc("VirtualAlloc")
	virtualFree    = kernel32.NewProc("VirtualFree")
	virtualProtect = kernel32.NewProc("VirtualProtect")
	flushCodeCache = kernel32.NewProc("FlushInstructionCache")

	preciseSystemTime       = kernel32.NewProc("GetSystemTimePreciseAsFileTime")
	queryPerformanceCounter = kernel32.NewProc("QueryPerformanceCounter")
	// counterFrequency is the number of ticks in a second. It never changes.
	counterFrequency = readCounter(kernel32.NewProc("QueryPerformanceFrequency"))
	counterStart     = readCounter(queryPerformanceCounter)
)

func readCounter(proc *syscall.LazyProc) int64 {
	var value int64
	if ok, _, err := proc.Call(uintptr(unsafe.Pointer(&value))); ok == 0 {
		panic(fmt.Errorf("%s: %w", proc.Name, err))
	}

	return value
}

// wallTime returns the nanoseconds since 1970. The clock of Go is not as precise as this one.
func wallTime() int64 {
	var now syscall.Filetime

	_, _, _ = preciseSystemTime.Call(uintptr(unsafe.Pointer(&now))) //nolint:dogsled // It has no result.

	return now.Nanoseconds()
}

// preciseTime returns the time since the start of the process. The clock of Go can stand still for half a millisecond.
func preciseTime() time.Duration {
	ticks := readCounter(queryPerformanceCounter) - counterStart

	return time.Duration(float64(ticks) / float64(counterFrequency) * float64(time.Second))
}

func allocate(address uintptr, size int, kind, protection uintptr) ([]byte, error) {
	address, _, err := virtualAlloc.Call(address, uintptr(size), kind, protection)
	if address == 0 {
		return nil, fmt.Errorf("VirtualAlloc: %w", err)
	}

	return bytesAt(address, size), nil
}

// reserveAddress reserves address space. It fails if the address is not 0 and not free.
func reserveAddress(address uintptr, size int) ([]byte, error) {
	return allocate(address, size, memReserve, pageNoAccess)
}

func (r *region) commit(start, end int) error { return r.commitAs(start, end, pageReadWrite) }

// commitCode is like commit, but the memory can also be executed.
func (r *region) commitCode(start, end int) error {
	return r.commitAs(start, end, pageExecuteReadWrite)
}

func (r *region) commitAs(start, end int, protection uintptr) error {
	_, err := allocate(uintptr(unsafe.Pointer(&r.data[start])), end-start, memCommit, protection)

	return err
}

// populate does nothing, see region_linux.go.
func (r *region) populate(_, _ int) {}

func unmap(memory []byte) {
	_, _, _ = virtualFree.Call(uintptr(unsafe.Pointer(&memory[0])), 0, memRelease) //nolint:dogsled
}

// mapCode returns a copy of the code that can be executed. Prepare can change it before.
func mapCode(code []byte, prepare func([]byte)) ([]byte, error) {
	memory, err := allocate(0, len(code), memReserve|memCommit, pageReadWrite)
	if err != nil {
		return nil, err
	}

	copy(memory, code)
	prepare(memory)

	var previous uint32

	result, _, err := virtualProtect.Call(
		uintptr(unsafe.Pointer(&memory[0])),
		uintptr(len(memory)),
		pageExecuteRead,
		uintptr(unsafe.Pointer(&previous)),
	)
	if result == 0 {
		unmap(memory)

		return nil, fmt.Errorf("VirtualProtect: %w", err)
	}

	return memory, nil
}

// flushCode must be called on arm64 when machine code has changed.
func flushCode(address, size uintptr) {
	const currentProcess = ^uintptr(0)

	// It can only fail with a wrong address.
	_, _, _ = flushCodeCache.Call(currentProcess, address, size) //nolint:dogsled
}

// systemErrorNumber returns the number that Linux has for an error of Windows, or 0.
func systemErrorNumber(err error) int64 {
	var number syscall.Errno
	if !errors.As(err, &number) {
		return 0
	}

	switch number {
	case 32, 33: // ERROR_SHARING_VIOLATION, ERROR_LOCK_VIOLATION
		return 16
	case 145: // ERROR_DIR_NOT_EMPTY
		return 39
	case 267: // ERROR_DIRECTORY
		return 20
	case 39, 112: // ERROR_HANDLE_DISK_FULL, ERROR_DISK_FULL
		return 28
	case 87, 123: // ERROR_INVALID_PARAMETER, ERROR_INVALID_NAME
		return errnoInvalid
	default:
		return 0
	}
}

// hasHugePages tells whether preferHuge does something.
const hasHugePages = false

// preferHuge does nothing, see region_linux.go.
func (r *region) preferHuge(_, _ int) {}
