<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Role "modem"

The modem's encoder and decoder, on modem-core-full (`externals/modem-core-full`,
built into the image by `cmake/modem_core.cmake`). On the DK1 it runs on A7
core 0. The station is simplex, so the encoder and the decoder share that
core: it transmits or receives, never both. The A7 is never the control
point; the M4 keys the radio and sends the audio.

## The transmit render

The role has M141's (2G ALE) transmit render, the same code modem-terminal
uses (`modem/m141/modulation/ale_tx_render.hpp`), in one task. It serves the
M4's render requests through the transmit render mailbox in SRAM3
(`common/include/link/tx_render.h`): a TWAS or TIS sounding from the
station's own address, rendered into the transmit storage as 16-bit PCM,
the data cache cleaned over it (`hal::cache::clean`), and its DDR address
and length handed back. The M4 streams it to the radio from there.

```
modem: transmit render service ready
modem: TWAS sounding from TEST1: 489216 samples (10192 ms of audio) rendered in 176 ms
```

Before it serves, at start-up, it renders two transmissions, prints a
digest of each (`tx_selftest.hpp`):

- a 30 s sounding from `TEST1`, built as modem-terminal builds one: one
  address, repeated to fill the duration (`ale_sounding_repetitions`);
- a call from `TEST1` to `TEST2` whose scanning prefix is extended to 30 s.

```
modem: transmit storage 16033 KB
modem: tx sounding: 3822 symbols e08e0019, 1467648 samples 9662a6f6, peak 16384, 629 ms
modem: tx scanning call: 4067 symbols 8a3c776d, 1561728 samples 963bd984, peak 16384, 575 ms
```

Each digest is an FNV-1a hash over the tribit symbols and over the samples
as signed 16-bit PCM, the form the M4 sends. The times are from a debug
build, from before modem-core-full was built at -O2 in every configuration.

The storage is room for the longest transmission either render can be asked
for: a little over 60 s of 48 kHz float audio, 16 MB, in `.bss.ext_ram`,
the board's large RAM outside the core's own memory. That is DDR on the DK1
and the SDRAM on the RT1170 EVK (started by `platform/imxrt1170/cm7/sdram_semc.c`).
The role renders only where the board defines `MODEM_TX_RENDER`; both boards
do. The DK1 is the one tested; the RT1170's M7 builds but has not run it.

## Checking it against the PC

`tools/tx_selftest_host.cpp` runs the same `tx_selftest.cpp` on the PC and
prints the same lines, without the times. The symbols must match exactly.
The samples matched exactly too (a float's last bit could differ between
newlib's `cosf` and the PC's, which would only rarely change a 16-bit
sample). Build it with any C++23 GCC, from the repository root:

```
g++ -std=c++23 -O2 -ffp-contract=off -fno-exceptions -fno-rtti \
    -I roles/modem -I externals/modem-core-full \
    roles/modem/tools/tx_selftest_host.cpp roles/modem/tx_selftest.cpp \
    externals/modem-core-full/modem/common/status.cpp \
    externals/modem-core-full/modem/common/types.cpp \
    externals/modem-core-full/modem/m141/fec/golay.cpp \
    externals/modem-core-full/modem/m141/fec/word_coding.cpp \
    externals/modem-core-full/modem/m141/modulation/ale_tx_render.cpp \
    externals/modem-core-full/modem/m141/modulation/tone_synth.cpp \
    externals/modem-core-full/modem/m141/words/ale_frame.cpp \
    -o tx_selftest_host
./tx_selftest_host
```

`-ffp-contract=off` matters: without it a compiler may fuse a*b+c, and the
samples would no longer round the same on both.

A sounding sent this way on the bench (the RT1170 radio simulator recording
the radio's USB audio OUT) matched the PC's render sample for sample and
decoded with modem-core-full's `modem_ale_2g_rx` with no errors.

## The receive decoder

The same task decodes the radio's receive audio with modem-core-full's
`Ale2GReceptionDecoder` (`modem/m141/rx/reception_decoder.hpp`), the
receive path modem-terminal uses. The M4's radio service copies the radio's
USB receive samples into a 341 ms ring in SRAM3 (`link/rx_shared.hpp`: the
ring at 0x8000, its counters and three reception slots at 0x4200). Each
pass of the task serves the render, then decodes what the ring holds,
converted to float, at most 4,096 samples per call. A new ring segment (a
gap: the ring overflowed, or the M4 stopped forwarding while it transmits
or A7-0 renders) finishes the old one and starts the decoder's next
segment. Each reception goes into a free slot for the M4, which publishes
it as an ALE1 reception event.

```
modem: receiver ready (modem-core-full Ale2GReceptionDecoder)
modem: heard a sounding from TEST1, 25 words, 0/48 vote disagreements, no SNR
modem: receiver: 1430848 samples in 30 s, decoding took 9% of their real time (longest call 124 ms, longest wait 152 ms); ring gaps 0, dropped 0
```

"Vote disagreements" is the mean of each word's non-unanimous votes: 0 is
every vote agreeing. There is no SNR when the burst had no quiet before it
on this channel. The load line comes every 30 s.

modem-core-full is built at `-O2` in every configuration
(`cmake/modem_core.cmake`), so the receiver keeps up in a debug image too.
Earlier DK1 measurements found approximately 3% of real time in silence
and high load in noise. Those were historical debug observations, not
performance limits for the current package. Measure the current image on
the intended board and channel conditions; a successful cross-build does
not establish a real-time audio margin.

Calls and automatic replies use the same renderer as soundings. The
control role owns their station state and requests each transmit leg.
