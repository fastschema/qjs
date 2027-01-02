/* Changes between the stack of the goroutine and the stack of the instance. The callee
 * saved registers of the C ABI are kept on the stack that is left. The offsets are those
 * of control in state.h. */
#define GO_SP 0
#define C_SP 8
#define REASON 16
#define ARGS 24

  .text
  .globl qjs_enter, qjs_resume, qjs_exit
  .hidden qjs_enter, qjs_resume, qjs_exit

#if defined(__x86_64__)

.macro save
  push %rbp
  push %rbx
  push %r12
  push %r13
  push %r14
  push %r15
.endm

.macro restore
  pop %r15
  pop %r14
  pop %r13
  pop %r12
  pop %rbx
  pop %rbp
  ret
.endm

/* void qjs_enter(control *, uint64_t (*function)(uint64_t *args)) calls the function on the
 * stack of the instance. */
  .p2align 4
qjs_enter:
  save
  mov %rsp, GO_SP(%rdi)
  mov C_SP(%rdi), %rsp
  and $-16, %rsp
  push %rdi
  sub $8, %rsp
  add $ARGS, %rdi
  xor %ebp, %ebp
  call *%rsi
  add $8, %rsp
  pop %rdi
  mov %rax, ARGS(%rdi)
  movq $0, REASON(%rdi)
  mov GO_SP(%rdi), %rsp
  restore

/* void qjs_resume(control *) goes on after the last call of qjs_exit. */
  .p2align 4
qjs_resume:
  save
  mov %rsp, GO_SP(%rdi)
  mov C_SP(%rdi), %rsp
  restore

/* void qjs_exit(control *) returns to Go. */
  .p2align 4
qjs_exit:
  save
  mov %rsp, C_SP(%rdi)
  mov GO_SP(%rdi), %rsp
  restore

#elif defined(__aarch64__)

/* x28 holds the goroutine and is never changed by the code.
 *
 * Another thread can have run the instance before, and can have written machine code. After an isb
 * this one does not use what it has read from that memory earlier. */
.macro save
  stp x29, x30, [sp, #-160]!
  stp x19, x20, [sp, #16]
  stp x21, x22, [sp, #32]
  stp x23, x24, [sp, #48]
  stp x25, x26, [sp, #64]
  str x27, [sp, #80]
  stp d8, d9, [sp, #96]
  stp d10, d11, [sp, #112]
  stp d12, d13, [sp, #128]
  stp d14, d15, [sp, #144]
  mov x9, sp
.endm

.macro restore
  mov sp, x9
  ldp x19, x20, [sp, #16]
  ldp x21, x22, [sp, #32]
  ldp x23, x24, [sp, #48]
  ldp x25, x26, [sp, #64]
  ldr x27, [sp, #80]
  ldp d8, d9, [sp, #96]
  ldp d10, d11, [sp, #112]
  ldp d12, d13, [sp, #128]
  ldp d14, d15, [sp, #144]
  ldp x29, x30, [sp], #160
  ret
.endm

  .p2align 4
qjs_enter:
  save
  str x9, [x0, #GO_SP]
  ldr x9, [x0, #C_SP]
  and x9, x9, #-16
  mov sp, x9
  str x0, [sp, #-16]!
  add x0, x0, #ARGS
  mov x29, xzr
  isb
  blr x1
  mov x10, x0
  ldr x0, [sp], #16
  str x10, [x0, #ARGS]
  str xzr, [x0, #REASON]
  ldr x9, [x0, #GO_SP]
  restore

  .p2align 4
qjs_resume:
  save
  str x9, [x0, #GO_SP]
  ldr x9, [x0, #C_SP]
  isb
  restore

  .p2align 4
qjs_exit:
  save
  str x9, [x0, #C_SP]
  ldr x9, [x0, #GO_SP]
  restore

#elif defined(__arm__)

/* r10 holds the goroutine, also for the signal handlers of Go. See build.sh. */
  .syntax unified
  .arm

.macro save
  push {r4, r5, r6, r7, r8, r9, r10, r11, lr}
  vpush {d8, d9, d10, d11, d12, d13, d14, d15}
.endm

.macro restore
  vpop {d8, d9, d10, d11, d12, d13, d14, d15}
  pop {r4, r5, r6, r7, r8, r9, r10, r11, pc}
.endm

  .type qjs_enter, %function
  .p2align 4
qjs_enter:
  save
  str sp, [r0, #GO_SP]
  ldr r2, [r0, #C_SP]
  bic r2, r2, #15
  mov sp, r2
  push {r0, r1}
  add r0, r0, #ARGS
  blx r1
  ldr r2, [sp]
  mov r3, #0
  str r0, [r2, #ARGS]
  str r1, [r2, #ARGS + 4]
  str r3, [r2, #REASON]
  ldr sp, [r2, #GO_SP]
  restore

  .type qjs_resume, %function
  .p2align 4
qjs_resume:
  save
  str sp, [r0, #GO_SP]
  ldr sp, [r0, #C_SP]
  restore

  .type qjs_exit, %function
  .p2align 4
qjs_exit:
  save
  str sp, [r0, #C_SP]
  ldr sp, [r0, #GO_SP]
  restore

#endif

  .section .note.GNU-stack, "", %progbits
