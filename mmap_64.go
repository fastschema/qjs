//go:build (linux || darwin) && (amd64 || arm64)

package qjs

import "syscall"

const mmapCall = syscall.SYS_MMAP
