//go:build amd64 || arm64 || arm

package qjs

import (
	"syscall"
	"unsafe"
)

const mapNoReserve = syscall.MAP_NORESERVE

// hasHugePages tells whether preferHuge does something.
const hasHugePages = true

const (
	// adviseHuge is MADV_HUGEPAGE.
	adviseHuge = 14
	// adviseWrite is MADV_POPULATE_WRITE.
	adviseWrite = 23
)

// populate gets memory that will be used from the system in one step, which is faster than one
// page at a time. Linux before 5.14 can not do it, and nothing is lost then.
func (r *region) populate(start, end int) {
	r.advise(start, end, adviseWrite)
}

// preferHuge asks for huge pages: the processor finds the memory faster then. Nothing is lost when the
// system has none.
func (r *region) preferHuge(start, end int) { r.advise(start, end, adviseHuge) }

func (r *region) advise(start, end int, advice uintptr) {
	address := uintptr(unsafe.Pointer(&r.data[start]))
	_, _, _ = syscall.Syscall(syscall.SYS_MADVISE, address, uintptr(end-start), advice) //nolint:dogsled
}
