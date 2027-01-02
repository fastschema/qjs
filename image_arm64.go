//go:build linux || darwin || windows

package qjs

import (
	_ "embed"
	"runtime"
)

//go:embed qjs_arm64.bin
var imageBytes []byte

// stackFactor must match STACK_FACTOR in csrc/qjs.h.
const stackFactor = 5

// supportsJIT is only true on Linux. macOS lets a thread either write or run such memory, which needs
// C functions of the system, and Windows needs one after each change of the code.
const supportsJIT = runtime.GOOS == "linux"

func supportsImage() bool { return true }
