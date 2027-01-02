//go:build amd64 || arm64

package qjs

import "syscall"

const mapNoReserve = syscall.MAP_NORESERVE

// hasHugePages tells whether preferHuge does something.
const hasHugePages = false

// populate does nothing, see region_linux.go.
func (r *region) populate(_, _ int) {}

// preferHuge does nothing, see region_linux.go.
func (r *region) preferHuge(_, _ int) {}
