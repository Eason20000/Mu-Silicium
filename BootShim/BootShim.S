/*
 * Image layout: [ BootShim | FD (FD_SIZE) | embedded payload (EMBEDDED_PAYLOAD_SIZE) ]
 *
 * The shim copies the FD to FD_BASE and enters it. x0 (the device tree a
 * Linux-style boot loader passes) is left untouched. With an embedded payload
 * the shim hands over where it was loaded:
 *
 *   x1 = physical address of the payload (directly after the loaded FD)
 *   x2 = payload size in bytes
 *   x3 = payload magic ("PAGANLNX")
 *
 * Without a payload x1..x3 are zero.
 */

#ifndef EMBEDDED_PAYLOAD_SIZE
#define EMBEDDED_PAYLOAD_SIZE 0
#endif

#define EMBEDDED_PAYLOAD_MAGIC 0x584E4C4E41474150

_Head:
  adr   x1, _Payload    /* Set _Entry address */
  b     _Start          /* Jump to the real code */

#if REQUIRES_KERNEL_HEADER == 1
_StackBase:
  .quad FD_BASE         /* Text Offset */

_StackSize:
  .quad FD_SIZE + (_Payload - _Head) + EMBEDDED_PAYLOAD_SIZE /* Image Size */
  .quad 0               /* Flags */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .ascii "ARM\x64"      /* ARM64 Magic */
  .long 0               /* Reserved */
#endif

_Start:
#if EMBEDDED_PAYLOAD_SIZE > 0
  /* x1 currently points at _Payload (the start of the appended FD). */
  ldr   x11, =FD_SIZE
  add   x11, x1, x11
  ldr   x12, =EMBEDDED_PAYLOAD_SIZE
  ldr   x13, =EMBEDDED_PAYLOAD_MAGIC
#else
  mov   x11, xzr
  mov   x12, xzr
  mov   x13, xzr
#endif
  mov   x4, x1
  ldr   x5, =FD_BASE
  cmp   x4, x5
  beq   _Entry
  ldr   x6,  =FD_SIZE

_CopyLoop:
  ldp   x2, x3, [x4], #16
  stp   x2, x3, [x5], #16
  subs  x6, x6, #16
  b.ne  _CopyLoop
  ldr   x5, =FD_BASE

_Entry:
  /* Publish the copied FD before executing it. */
  dsb   sy
  mrs   x9, ctr_el0
  ubfx  x9, x9, #16, #4
  mov   x10, #4
  lsl   x9, x10, x9
  sub   x10, x9, #1
  bic   x8, x5, x10
  ldr   x7, =FD_SIZE
  add   x7, x5, x7

_CleanLoop:
  dc    cvac, x8
  add   x8, x8, x9
  cmp   x8, x7
  b.lo  _CleanLoop
  dsb   sy
  ic    iallu
  dsb   sy
  isb

  /* Hand the embedded payload to SEC (x0 stays the stock DT pointer). */
  mov   x1, x11
  mov   x2, x12
  mov   x3, x13
  br    x5

_Dead:
  b     _Dead

.text
.align 4
.ltorg

_Payload:
