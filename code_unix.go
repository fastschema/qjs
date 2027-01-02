//go:build (linux && (amd64 || arm64 || arm)) || (darwin && amd64)

package qjs

import "syscall"

// commitCode is like commit, but the memory can also be executed.
func (r *region) commitCode(start, end int) error {
	return protect(r.data[start:end], protReadWrite|syscall.PROT_EXEC)
}
