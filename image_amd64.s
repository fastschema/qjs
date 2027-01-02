//go:build linux || darwin || windows

#include "textflag.h"

// func callImage(address uintptr, control *control, function uintptr)
// The function changes to the stack of the instance and keeps the registers that C must keep.
TEXT ·callImage(SB), 0, $16-24
	MOVQ address+0(FP), AX
	MOVQ control+8(FP), DI
	MOVQ function+16(FP), SI
	CALL AX
	RET

// func cpuid(function uint32) (ecx uint32)
TEXT ·cpuid(SB), NOSPLIT, $0-12
	MOVL function+0(FP), AX
	XORL CX, CX
	CPUID
	MOVL CX, ecx+8(FP)
	RET
