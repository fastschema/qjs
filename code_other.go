//go:build (linux && (amd64 || arm64 || arm)) || (darwin && amd64) || (windows && (amd64 || arm64))

package qjs

import (
	"runtime"
	"unsafe"
)

// codeFunction returns the address of a function of the system for machine code, see csrc/state.h.
func codeFunction(which uint64) uint64 {
	if which == codeFlush && runtime.GOOS == "windows" {
		return flushInGo
	}

	return 0
}

// makeCode returns memory for machine code from start to end of the code space, which is the end of the
// region.
func (r *region) makeCode(start, end int) (uintptr, error) {
	offset := len(r.data) - codeSpace

	err := r.commitHuge(offset+start, offset+end, offset+hugePage, len(r.data), r.commitCode)
	if err != nil {
		return 0, err
	}

	return uintptr(unsafe.Pointer(&r.data[offset+start])), nil
}
