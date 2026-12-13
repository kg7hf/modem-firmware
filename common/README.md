<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# common: portable code and interfaces the roles share

What more than one role, image or platform must agree on, kept in one place
so a change cannot reach only one side. No chip headers.

`common/include` is the include root, so each header is included with its
folder: `#include "hal/console.hpp"`.

* `include/hal/`: the hardware interface the roles program against
  (console, LED, system start-up and reset cause, the other cores, time,
  the hardware watchdog, USB controllers, the `Result` vocabulary). C++23. Each platform and board implements it, and an
  image links exactly one implementation.
* `include/ipc/` (to come): the messages between roles on different cores,
  their ring layouts and a layout version, so each core can refuse a peer
  built from a different layout.
* `src/image_main.cpp`: every image's `main()` and FreeRTOS hooks: start-up
  (`hal::system::init()`), the hardware watchdog, and the image's own duty
  as its first supervised os-frameworks service (the other cores on the
  boot core, the heartbeat on a secondary core). Then the image's roles and
  the scheduler. The build generates each image's `image_config.hpp`
  (`cmake/image.cmake`).
* `src/firmware_board`: the os-frameworks `Board` on top of `hal::`: the
  time, feeding the hardware watchdog, and the critical-fault record (in
  RAM for now; on the SD card later).

Nothing chip-specific goes here. A chip's memory map and its own inter-core
blocks (on the STM32MP15, the A7-to-M4 hand-off) belong to that platform:
`platform/<chip>/include/`.
