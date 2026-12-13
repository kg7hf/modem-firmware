# NXP i.MX RT1176 device headers

Register definitions for the i.MX RT1176 (both cores), unmodified, as NXP
publishes them. Only the headers are taken: no SDK drivers, board files,
start-up code or linker scripts. The firmware programs the chip through
these definitions directly (`platform/imxrt1170`).

| Here | Source | Version |
|---|---|---|
| `MIMXRT1176/MIMXRT1176_cm7.h`, `_cm7_COMMON.h`, `_cm7_features.h`, the three `cm4` files, `system_MIMXRT1176_cm7.h`, `system_MIMXRT1176_cm4.h` | <https://github.com/nxp-mcuxpresso/mcux-devices-rt>, `RT1170/MIMXRT1176/` | commit `85cc37edc7b9d00a69f41b1072e8cb19ae6e5311` |
| `periph/PERI_*.h` (105 files: every peripheral header the device headers include) | same, `RT1170/periph/` | same commit |
| `LICENSE` (BSD-3-Clause) | same, `LICENSE` | same commit |

The repository has no release tags, so the commit is the pin. To update,
fetch the same files at a newer commit and record it here.

`core_cm7.h` (CMSIS-Core(M), Apache-2.0) is in `third_party/cmsis/Core/Include`,
from <https://github.com/ARM-software/CMSIS_5> tag `5.6.0`: the same
CMSIS-Core(M) 5.3 as the `core_cm4.h` and `cmsis_gcc.h` already there.
