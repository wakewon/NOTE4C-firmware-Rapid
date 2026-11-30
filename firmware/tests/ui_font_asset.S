#ifdef __APPLE__
.const
.global __binary_planner_pixel_16_dat_start
__binary_planner_pixel_16_dat_start:
#else
.section .rodata
.global _binary_planner_pixel_16_dat_start
_binary_planner_pixel_16_dat_start:
#endif
.incbin "main/assets/planner-font/planner_pixel_16.dat"
#ifndef __APPLE__
.section .note.GNU-stack,"",@progbits
#endif
