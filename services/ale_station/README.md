<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# ale_station: the board's end of modem-terminal's remote ALE station

modem-terminal's ALE screen can drive a station on the PC or on this board.
For the board it connects over the PC link (the M4's USB CDC port on the
DK1) and speaks [ALE1, defined in the public wire reference](https://github.com/kg7hf/modem-terminal/blob/main/docs/reference/ale1-wire.md).
Only control and decoded data cross it; no audio. The
[shared station explainer](https://github.com/kg7hf/modem-workspace/blob/main/docs/explainers/shared-ale-station.md)
follows the local and embedded command paths, and the
[explainer index](https://github.com/kg7hf/modem-workspace/blob/main/docs/explainers/README.md)
links the related algorithms and subsystem guides.

```
ale1_wire.hpp/.cpp       frame header, bounded little-endian readers/writers for the field grammar
endpoint.hpp/.cpp        the endpoint: transport reset, TransportReady, Hello and the session,
                         heartbeat lease, request IDs, the operations below
endpoint_radio.cpp       ALE1 1.1: ReadRadio and ApplyRadio (the radio setup)
radio_store.hpp/.cpp     the saved radio setup: two one-block slots after the Settings slots
settings.hpp/.cpp        the Settings record: kept as its wire bytes, validated with field errors
settings_store.hpp/.cpp  the saved record on a block device: two slots, the header written last
station.hpp/.cpp         the station: receive, scan through the selected group, the loss policy
tx_policy.hpp            the TX inhibit in its two parts: the operator's and controller's policy, and the transmit path's readiness
events.hpp               the RAM event ring (receptions, config changes, health), read with ReadEvents
reception_store.hpp/.cpp the reception events' bodies, kept beside the ring (SRAM1 on the DK1)
sources.cmake            ALE_STATION_SOURCES / ALE_STATION_INCLUDE_DIRS for the control role
tests/                   the station's host tests: calls and the scan around them, on the PC with a fake radio
                         and renderer and modem-core-full's link station (tests/CMakeLists.txt says how to run them)
tools/ale1_probe.py      a PC-side check of all of it, against the board
```

Portable C++ with no chip headers and no allocation. The byte stream is
`link/pc_link.hpp`, provided by the io role; the block device is
`hal/storage.hpp`: on both boards the SD card's `modem-settings.bin`, a
contiguous 64 KiB file on its FAT or exFAT volume, written as raw blocks
(`common/src/storage_sd.cpp`; on the DK1 the card's "data" partition,
formatted by the card writer, falling back to its "config" partition,
LBA 17442-19489; on the EVK the radio simulator's exFAT card); the radio is
`link/radio_tuner.hpp`, provided by the io role's radio service, which
sets the frequency and USB mode over CI-V. The control role services
the endpoint every 10 ms from one supervised task and loads the saved
record at start: the station comes up with it active, stopped.

A reused request ID is never executed again and gets unknown; the board
keeps no outcomes, so GetRequestResult always answers not retained.

## The first exchange

1. The PC opens the COM port, drives DTR low, purges, drives DTR high.
2. The board sends TransportReady (48 bytes: header, then the
   `transport_epoch` it advanced on that reset) every 250 ms.
3. The PC sends Hello with that epoch; the board answers with a session and
   HelloInfo (device ID = chip UID, firmware build, limits, the operations it
   supports, heartbeat 1,000 ms and lease 3,000 ms).
4. The PC heartbeats every second, syncs UTC (GetTime, SetUtc), and reads
   the Snapshot and the active and saved settings.

## What works

| Operation | State |
|---|---|
| Transport reset, TransportReady, Hello, Heartbeat, lease expiry, Detach | done |
| Request-ID high-water (reuse gets unknown), wrong session/boot (stale) | done |
| GetTime, SetUtc (UTC mapping from the PC, expiry) | done |
| GetSnapshot (full and unchanged) | done; receive, scan, channel, frequencies, hold, readiness, actions |
| ReadEvents | done: reception, config_change (activation, save) and health (scan fault, controller loss), 32 retained, UTC frozen at publication; none pushed. A reception carries its capture time (basis 1: where its last sample lies behind the receive ring's newest, within 350 ms) and UTC, or its publication time (basis 2, no UTC) when its segment has passed |
| Reception events | done: each reception A7-0 decodes (sounding, call or partial frame) while receive is on, with its origin, destination, the confirmed frequency, conclusion, flags, raw words (32 kept), commands (4 kept; more mark it truncated), the local quality and the estimated SNR; the event's sample position is the decoder's segment and sample. The Snapshot's source_frames, source_gap_events and observation_drops count the receive audio |
| GetRequestResult | always not retained |
| ReadSettings (active, saved), ValidateSettings (field errors), ApplySettings (volatile, durable), SaveSettings | done; saved on the SD card, loaded at start |
| SetReceiveEnabled | done: receive intent; receiving while the radio confirms RX, the radio's audio decoded on A7-0 |
| Scan start, hold, resume, stop | done: the selected group's channels in member order at its dwell, each tune confirmed by read-back; hold and resume advance the command scope. A hold sent while a channel is being tuned is accepted and waits for that channel: it completes, holding it, when the radio confirms it, and fails (cancelled) if the tune fails, the scan stops or it is resumed first; the Snapshot lists it as pending meanwhile. A slow radio tunes for a large part of each step (the FT-817 about 0.45 s of 1.65 s), and refusing a hold then bounced the press The radio takes modem-terminal's scan steps (radio-control-full's `ChannelControl`): split off and the tuner out when the scan starts, the tuner out on each band, split off again when it stops |
| Signal hold (ScanPhase 4) | done: an ALE word A7-0 accepts on the confirmed channel pauses the dwell; each further word holds it one more frame gap (five words, 1.96 s), as modem-terminal's scan coordinator does; a concluded reception, or a frame gap with no word, resumes the dwell where it paused. Hold is taken from it as from scanning. Not yet tried against a live sounding |
| Parked TX frequency (station feature bit 0) | done: 1.8 to 54 MHz and not a channel of the selected group; while scanning, VFO B is parked there with split on and the scan runs on VFO A |
| StopAle | done: scan and receive retired |
| ResumeAfterControllerLoss | done: clears the loss hold, restores receive and a running scan |
| Loss policy | 1 carries on; 2 keeps receive and scan, holds TX; 3 stops both and holds until resumed |
| SetTransmitEnabled | done: true saves the TX preference (the active record with only that field changed, a new revision, durable, then active); false inhibits TX at once, then saves it off, after any write in progress (a failed save latches save_failed_disable until a successful true), cutting a sounding short. With permission on, TX is effective once A7-0's renderer is up and the radio's audio OUT runs (else held as output_not_ready) |
| Sound (TWAS, TIS) | done: on a held, confirmed channel (Scope E,C,H) with TX effective. Both the channel and selected group must allow TX, and the group must allow sounding. The command is refused before rendering or keying when any of these permissions is off. A7-0 renders a sounding from the active record's own address, its sounding length long (`render_client.hpp`, through SRAM3); the radio service keys on the held channel (split off, the tuner in), streams the samples into the radio's USB audio, unkeys once they have played and restores the scan's receive arrangement; completed then, the channel still held. StopAle, Scan stop, TX disabled or a controller loss (policies 2, 3) cut it short through the same unkey |
| Call (ordinary, directed LQA) | done (station_link.cpp, endpoint_link.cpp): modem-core-full's `Ale2GLinkStation`, as modem-terminal runs it. On a confirmed channel the station is staying on (Scope E,C,H): one held with Scan hold, or the last channel of a stopped scan while receive is on. The channel must allow TX, with its group, the plan must still name it at that frequency, and TX must be effective. A stopped scan is not started or held for the call and is still stopped when the exchange or the link ends; while the call lasts, Scan start, SetReceiveEnabled(false), ApplySettings and ApplyRadio are busy, and Scan stop or StopAle ends it. Each leg the core asks for is rendered by A7-0 (the call as a scanning call filling the call-scan length) and keyed, played and unkeyed like a sounding. Completed when linked; the peer's LQA report is in the Snapshot (peer_lqa) and a peer_lqa event. Tested on the air with the FT-817: linked with KG7HF, its report BER 0 |
| Automatic answer | done: with the record's auto_answer and TX permitted, a call addressed exactly to this station that invites a response is answered (never a sounding or another station's call); the response carries this station's BER code (vote disagreements, Table A-XIII) when the caller asks for LQA. A running scan is held for the exchange and resumes after it; a stopped scan stays stopped and a held channel stays held. Controller-loss policy 2 also restores that running scan after cancelling the exchange, once its transmit leg has released the radio; TX remains inhibited. Tested on the air: KG7HF called KG7HF1 with LQA and linked |
| Unlink | done (Scope E,C,L): the termination sent; completed when it has gone out. StopAle, Scan stop and a controller loss (policies 2, 3) drop a link locally |
| Directed LQA call: its own termination | done (station_link.cpp): a directed LQA call is made to exchange the measurements, so the station that made it ends the link itself. When the handshake is complete and its acknowledgment has been played and unkeyed, it waits one frame gap (five redundant words, so the peer reads the acknowledgment and the termination as two frames) and sends the termination Unlink sends. Only the caller does this; the station that answered waits for the termination like any other. An ordinary call stays linked until Unlink. The peer's report is delivered when its response arrives, before any of this. The termination is not keyed with TX switched off or in a controller-loss hold: that is the operator's and the controller's decision (`tx_policy.hpp`), and it cancels the termination for good. A transmit path that is only not ready for a moment (the renderer, or the radio's audio OUT) is not that: the termination waits for it, at most 5 s after the gap, and past that bound nothing is keyed even if the path is ready by then. It is tried once. When it cannot be started (TX off, or the path not ready inside the bound) the station stays linked and says so, and Unlink still works. When it was started and its playback failed, the station releases the link locally, as for any failed leg: the link ends here with cause device_fault, the peer may still be linked, and it is not sent again. A call whose response carried no report still ends itself, and its detail says the peer sent no LQA report; no peer_lqa is published for it. The scan is left as the call found it: stopped or held. A peer that misses the termination leaves the link at its own inactivity timeout (the row below). Host tests only so far; not yet tried on the air |
| Link events | done: link_transition (3) on every phase change (exchange id, origin, cause, the local BER, the confirmed channel) and peer_lqa (5); peer_lqa carries time_basis 2 (publication) with no UTC |
| CallWithMessage, SendLinkedMessage | not advertised: rejected/unsupported |
| ALE1 1.1: ReadRadio, ApplyRadio (`docs/design/radio-selection.md`) | done: Hello selects 1.1 when the PC's range reaches it (else 1.0, with neither offered). ReadRadio returns the catalog, the saved radio setup and the binding; ApplyRadio validates a setup against the catalog (field errors 27 to 33), is refused busy while receive, a scan or a transmission runs, saves it to the card and hands it to the radio service, which rebinds; a config_change event follows. The saved setup (or automatic) is handed over at start, before anything binds |
| Link inactivity timeout (MIL-STD-188-141D A.5.5.3.5.2) | done (station_link.cpp): a link with no ALE traffic for the timeout is left, with nothing sent, link cause 8 (inactivity) and the diagnostic "link ended: no ALE traffic within the inactivity timeout". The timer is modem-core-full's wait-for-activity timer; the station keeps none of its own and gives the core the setting's value when it configures the link (0 turns the timer off). The core counts a frame from the linked peer addressed to this station, and this station's own linked frames. It does not see voice, a data waveform or a key from the radio's front panel: the station has no indication of any of them, so a link used only for voice ends at the timeout. Set the timeout longer, or to 0, for such a link. A scan the link interrupted resumes; a held channel stays held |
| ALE1 1.2: the link timeout setting | done: Settings schema 2 is schema 1 with `link_timeout_seconds:u32` after `loss_policy`: 0 for no timeout, else 1 to 3600 s, default 30 (field error 34). Hello selects the highest of 1.0, 1.1 and 1.2 the PC's range reaches. A 1.2 session reports station feature bit 4, reads and applies schema 2, and gets link cause 8. A 1.0 or 1.1 session is as it was: feature bits 0x0001, schema 1, and cause 6 (the link closed) with the same diagnostic. A record in the other schema than the session's is refused (field 1, unsupported), so a timeout is never set by a session that did not negotiate it and never dropped unnoticed. The station holds and saves every record at schema 2. A schema 1 record, from an earlier session or from a card written by earlier firmware, is held with 30 s, which is what it meant; the card keeps its schema 1 copy until the next save. A session below 1.2 cannot see or keep a timeout a 1.2 session set: it reads schema 1, and a whole record it applies puts 30 s back. SetTransmitEnabled changes only the TX preference and keeps the timeout. The settings change only on an idle station (no scan, no exchange, no link), so a link that is up keeps the timeout it started with. Firmware from before this change does not read a schema 2 record: after a downgrade the station starts with no saved settings until a record is applied again |
| Version and capabilities requests (MIL-STD-188-141D A.5.6.6) | done in modem-core-full, nothing set here: a call or a response that asks for the version or the capabilities is answered inside the handshake, in the response or the acknowledgment, which is longer by the answers (one frame, at most `txrFRAME_WORDS_MAX` words). The station sets neither answer, so the core's defaults go out: the capabilities the core can state for itself (it accepts AMD, answers LQA requests, and the inactivity timeout of the settings record as its Twa code) and the text "MODEM-CORE ALE 2G". A station that is not asked sends what it sent before. Not done: the station's own version text and capabilities. |

Check it with the board on the PC link (PC_LINK_PORT here); `--settings` also
writes a test record to the card, `--tx` turns TX permission on and off
(two more card writes, leaving it off), and `--scan` scans its group on the
radio and checks loss policy 3:

    python services/ale_station/tools/ale1_probe.py PC_LINK_PORT --settings --tx --scan --lease

`--park HZ` gives the test record a parked TX frequency (5357000, say).
`--radio` reads the radio catalog, setup and binding and checks the
refusals (a bad baud; any change while receiving); `--radio SETUP` also
applies one (`auto`, `ic9100`, `simulator`, or
`ft817[,baud[,stop_bits[,audio_path]]]`), which writes the card and
rebinds the radio. `--ale1-10` says Hello as a 1.0 client.
`--sound` holds a channel and sends a TWAS and a TIS sounding: it keys the
radio, so on the bench the RT1170 radio simulator records each to its card
(`MEDIA LOCAL` first; `RADIO?` names the file). Decode a capture with
modem-core-full's `modem_ale_2g_rx`, from the WAV's top two bytes per frame
(the modem's 16-bit samples).

On the bench the radio is the RT1170 radio simulator. Choose its receive WAV
from the PC over the EVK's debug port (`MEDIA LOCAL`, `OUTPUT USB`,
`LOAD:<file>.WAV`, a file in the card's `/WG/`; waveform-generator-full
docs/radio-extensions.md); a tune starts it playing as the radio's receive
audio. Without one it still tunes, silently. `--receive SECONDS` receives
on the group's first channel for that long and lists the reception events:
with a `--sound` capture loaded (`LOAD:R000016.WAV`), A7-0 hears the
station's own TWAS sounding:

    python services/ale_station/tools/ale1_probe.py PC_LINK_PORT --receive 30

## Next

1. Transmit: Call, then the linked operations.
2. The Windows Usbser selective-suspend policy (an MS OS descriptor), so a
   connected PC does not suspend the port.
