//go:build linux || darwin || windows

#include "textflag.h"

// func callImage(address uintptr, control *control, function uintptr)
// The function changes to the stack of the instance and keeps the registers that C must keep.
TEXT ·callImage(SB), 0, $16-24
	MOVD address+0(FP), R2
	MOVD control+8(FP), R0
	MOVD function+16(FP), R1
	CALL (R2)
	RET
