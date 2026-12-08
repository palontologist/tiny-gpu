.section .text.init
.globl _start
_start:
  la sp, __stack_top
  call main
  /* HTIF exit: tohost = (exit_code << 1) | 1 */
  slli a0, a0, 1
  ori  a0, a0, 1
  la   t0, tohost
  sd   a0, 0(t0)
1:
  j 1b

.section .tohost,"aw",@progbits
.align 6
.globl tohost
tohost: .dword 0
.globl fromhost
fromhost: .dword 0

.section .bss
.align 4
__stack_bottom:
.skip 4096
__stack_top:
