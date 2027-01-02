//go:build linux || darwin || windows

package qjs

import _ "embed"

//go:embed qjs_amd64.bin
var imageBytes []byte

// stackFactor must match STACK_FACTOR in csrc/qjs.h.
const stackFactor = 4

const supportsJIT = true

func cpuid(function uint32) (ecx uint32)

// supportsImage returns true if the processor has the instructions of x86-64-v2, which the image needs.
func supportsImage() bool {
	const (
		sse3   = 1 << 0
		ssse3  = 1 << 9
		sse41  = 1 << 19
		sse42  = 1 << 20
		popcnt = 1 << 23
		needed = sse3 | ssse3 | sse41 | sse42 | popcnt
	)

	return cpuid(1)&needed == needed
}
