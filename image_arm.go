//go:build linux

package qjs

import (
	_ "embed"
	"encoding/binary"
	"os"
)

//go:embed qjs_arm.bin
var imageBytes []byte

// stackFactor must match STACK_FACTOR in csrc/qjs.h.
const stackFactor = 4

// supportsJIT is false because there is no JIT for ARM with 32 bits.
const supportsJIT = false

// supportsImage returns false for processors before ARMv7. Programs for them have GOARM=5 or GOARM=6.
func supportsImage() bool {
	const (
		// These are AT_HWCAP and HWCAP_VFPv3 of Linux. All processors with ARMv7 that can run Linux
		// programs with GOARM=7 have VFPv3, and older ones do not.
		hardwareKey = 16
		hasVFPv3    = 1 << 13
	)

	data, err := os.ReadFile("/proc/self/auxv")
	if err != nil {
		return true
	}

	for ; len(data) >= 2*pointerSize; data = data[2*pointerSize:] {
		if binary.LittleEndian.Uint32(data) == hardwareKey {
			return binary.LittleEndian.Uint32(data[pointerSize:])&hasVFPv3 != 0
		}
	}

	return true
}
