/* linux_svc.s -- Full register-preserving trampoline bridge for Linux ARM64 svc #0. */
.text
.align 4
.global vk_linux_svc_bridge
.type vk_linux_svc_bridge, %function

/* Entered from per-module RX header via:
 *   stp x16, x17, [sp, #-16]!
 *   ldr x17, #12
 *   br  x17
 * Caller X29/X30 were already saved at [sp, #16] by stub_i, and LR points to stub_i+8.
 */
vk_linux_svc_bridge:
  sub  sp, sp, #544
  stp  x29, x30, [sp, #0]
  mov  x29, sp

  stp  x1,  x2,  [sp, #16]
  stp  x3,  x4,  [sp, #32]
  stp  x5,  x6,  [sp, #48]
  stp  x7,  x8,  [sp, #64]
  stp  x9,  x10, [sp, #80]
  stp  x11, x12, [sp, #96]
  stp  x13, x14, [sp, #112]
  stp  x15, x18, [sp, #128]
  mrs  x9, nzcv
  stp  x9,  xzr, [sp, #144]

  stp  q0,  q1,  [sp, #160]
  stp  q2,  q3,  [sp, #192]
  stp  q4,  q5,  [sp, #224]
  stp  q6,  q7,  [sp, #256]
  stp  q16, q17, [sp, #288]
  stp  q18, q19, [sp, #320]
  stp  q20, q21, [sp, #352]
  stp  q22, q23, [sp, #384]
  stp  q24, q25, [sp, #416]
  stp  q26, q27, [sp, #448]
  stp  q28, q29, [sp, #480]
  stp  q30, q31, [sp, #512]

  /* Marshal Linux ARM64 svc regs (x8=nr, x0..x5=a0..a5) -> C args (x0=nr, x1..x6=a0..a5) */
  mov  x6, x5
  mov  x5, x4
  mov  x4, x3
  mov  x3, x2
  mov  x2, x1
  mov  x1, x0
  mov  x0, x8
  bl   vk_linux_svc_dispatch

  /* Keep returned x0 intact; restore all SIMD, flags, and caller-saved GPRs */
  ldp  q30, q31, [sp, #512]
  ldp  q28, q29, [sp, #480]
  ldp  q26, q27, [sp, #448]
  ldp  q24, q25, [sp, #416]
  ldp  q22, q23, [sp, #384]
  ldp  q20, q21, [sp, #352]
  ldp  q18, q19, [sp, #320]
  ldp  q16, q17, [sp, #288]
  ldp  q6,  q7,  [sp, #256]
  ldp  q4,  q5,  [sp, #224]
  ldp  q2,  q3,  [sp, #192]
  ldp  q0,  q1,  [sp, #160]

  ldr  x9, [sp, #144]
  msr  nzcv, x9

  ldp  x15, x18, [sp, #128]
  ldp  x13, x14, [sp, #112]
  ldp  x11, x12, [sp, #96]
  ldp  x9,  x10, [sp, #80]
  ldp  x7,  x8,  [sp, #64]
  ldp  x5,  x6,  [sp, #48]
  ldp  x3,  x4,  [sp, #32]
  ldp  x1,  x2,  [sp, #16]
  ldp  x29, x30, [sp, #0]
  add  sp, sp, #544

  ldp  x16, x17, [sp], #16
  ret
.size vk_linux_svc_bridge, .-vk_linux_svc_bridge
