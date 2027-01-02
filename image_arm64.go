//go:build linux || darwin || windows

package qjs

import _ "embed"

//go:embed qjs_arm64.bin
var imageBytes []byte

// stackFactor must match STACK_FACTOR in csrc/qjs.h.
const stackFactor = 5

const supportsJIT = true

func supportsImage() bool { return true }
