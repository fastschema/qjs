package qjs

import (
	"syscall"
	"unsafe"
)

// On Apple silicon, memory can only be written and executed if it was mapped with MAP_JIT. A thread can do
// one of both at a time, and a function of the system changes that for the thread that calls it.

//go:cgo_import_dynamic libc_pthread_jit_write_protect_np pthread_jit_write_protect_np "/usr/lib/libSystem.B.dylib"
//go:cgo_import_dynamic libc_sys_icache_invalidate sys_icache_invalidate "/usr/lib/libSystem.B.dylib"

// These are the addresses of functions that jump to the ones of the system, see code_darwin_arm64.s.
var jitWriteProtect, icacheInvalidate uintptr

// codeFunction returns the address of a function of the system for machine code, see csrc/state.h.
func codeFunction(which uint64) uint64 {
	switch which {
	case codeProtect:
		return uint64(jitWriteProtect)
	case codeFlush:
		return uint64(icacheInvalidate)
	default:
		return 0
	}
}

// makeCode returns memory for machine code from start to end of the code space. It is not in the region,
// because the system does not replace a part of other memory with such memory.
func (r *region) makeCode(start, _ int) (uintptr, error) {
	if r.code == nil {
		const (
			flags      = syscall.MAP_PRIVATE | syscall.MAP_ANON | syscall.MAP_JIT | mapNoReserve
			protection = protReadWrite | syscall.PROT_EXEC
		)

		// Pages that are not used need no memory.
		code, err := mapMemory(0, codeSpace, protection, flags)
		if err != nil {
			return 0, err
		}

		r.code = code
	}

	return uintptr(unsafe.Pointer(&r.code[start])), nil
}
