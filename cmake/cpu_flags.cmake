# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Per-core CPU flags.  The same compiler builds images for two cores, so the
# CPU flags go on each target (compile and link: the link picks the matching
# newlib multilib) rather than into the toolchain file.

# Cortex-A7: ARMv7-A, VFPv4-D32 + NEON, hard float, ARM state.
# -mno-unaligned-access: the start-up code runs before the MMU is on, when
# every data access is strongly ordered and an unaligned access faults.
set(CPU_FLAGS_CA7 -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -marm -mno-unaligned-access)

# Cortex-M4: ARMv7E-M, single-precision FPv4, hard float, Thumb.
set(CPU_FLAGS_CM4 -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard)

# Cortex-M7: ARMv7E-M, double-precision FPv5, hard float, Thumb.
set(CPU_FLAGS_CM7 -mcpu=cortex-m7 -mthumb -mfpu=fpv5-d16 -mfloat-abi=hard)

# Cortex-R5F (TI AM64x): ARMv7-R, VFPv3-D16 (double precision), hard float,
# ARM state.  -mno-unaligned-access: with the MPU off every data access is
# strongly ordered and an unaligned one faults.  The link picks newlib's
# generic ARMv7 hard-float multilib (thumb/v7+fp/hard), which the R5F runs.
set(CPU_FLAGS_CR5F -mcpu=cortex-r5 -mfpu=vfpv3-d16 -mfloat-abi=hard -marm -mno-unaligned-access)

function(target_cpu_ca7 target)
    target_compile_options(${target} PRIVATE ${CPU_FLAGS_CA7})
    target_link_options(${target} PRIVATE ${CPU_FLAGS_CA7})
endfunction()

function(target_cpu_cm4 target)
    target_compile_options(${target} PRIVATE ${CPU_FLAGS_CM4})
    target_link_options(${target} PRIVATE ${CPU_FLAGS_CM4})
endfunction()

function(target_cpu_cr5f target)
    target_compile_options(${target} PRIVATE ${CPU_FLAGS_CR5F})
    target_link_options(${target} PRIVATE ${CPU_FLAGS_CR5F})
endfunction()

function(target_cpu_cm7 target)
    target_compile_options(${target} PRIVATE ${CPU_FLAGS_CM7})
    target_link_options(${target} PRIVATE ${CPU_FLAGS_CM7})
endfunction()
