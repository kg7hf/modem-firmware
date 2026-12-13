# CMSIS vendor files

These are upstream CMSIS headers, kept under their original Apache-2.0
terms. Replace headers from a documented revision rather than editing them.

| Directory | Exact upstream source | Licence |
|---|---|---|
| `Core/Include` | [CMSIS_5 5.6.0](https://github.com/ARM-software/CMSIS_5/tree/b5f0603d6a584d1724d952fd8b0737458b90d62b), `CMSIS/Core/Include` | `Core/LICENSE.txt`, copied from that revision's root `LICENSE.txt` |
| `Core_A/Include` | [STM32CubeMP1 FW V1.7.0](https://github.com/STMicroelectronics/STM32CubeMP1/tree/525d2499658d817a9e669eb17e66390906954895), `Drivers/CMSIS/Core_A/Include` | `LICENSE.txt` |
| `Device/ST/STM32MP1xx/Include` | Same STM32CubeMP1 revision, `Drivers/CMSIS/Device/ST/STM32MP1xx/Include` | `Device/ST/STM32MP1xx/LICENSE.txt` |

Core(M) includes the CM4 and CM7 headers, compiler support and MPU helpers.
All six selected files match the CMSIS_5 revision above. The Core(M)
licence was repaired from that revision; the previous file contained an
HTTP error response rather than licence text.

The device selection includes STM32MP157D A7 and M4 headers. Build flags
select `STM32MP157Dxx` with `CORE_CA7` or `CORE_CM4`. The A7 project's
`system_stm32mp1xx_A7.h` is firmware code under
`platform/stm32mp15/ca7/include`, not an upstream vendor file.
