//go:build linux

#include "textflag.h"

// func callImage(address uintptr, control *control, function uintptr)
// The function changes to the stack of the instance and keeps the registers that C must keep.
TEXT ·callImage(SB), 0, $8-12
	MOVW address+0(FP), R2
	MOVW control+4(FP), R0
	MOVW function+8(FP), R1
	CALL (R2)
	RET
