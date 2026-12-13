<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Choosing the board's radio from modem-terminal

Status: design, with the firmware side built on `feat/radio-selection`. The
PC side (codec, provider, the Radio page) is modem-terminal's, to be agreed
with its implementer. ALE1's normative reference stays modem-terminal's
`docs/AI/design/modem.terminal.remote-ale-wire.md`; section 3 below is the
proposed addition to it.

## 1. Why the board cannot work it out

Today the board picks the radio from the USB identity of the device that
carries its serial port (`services/radio_host/radio/radio_link.c`, the
profile table): the IC-9100 is two CP2102 bridges (10C4:EA60) behind a hub,
told apart by the serial string's last letter, and the RT1170 radio
simulator is CAFE:4012. Every radio is then driven as Icom CI-V at 19200
baud.

The FT-817 reaches the board through a Digirig: one CP2102, also
10C4:EA60, and a C-Media USB audio device. Its USB identity is the
IC-9100's, so the board would take it for an IC-9100 and either refuse it
(no A/B role) or send it CI-V at 19200. No USB property tells the two
apart reliably: the serial strings are the bridge's own, and the hub
topology depends on the cable. The person at the station knows which radio
is plugged in, so modem-terminal tells the board, as it already tells
itself on the PC (the Settings page's Radio combo, `supported_radio_models()`).

## 2. The model

- The board has a **catalog**: the radios its firmware can drive. Each
  entry says what can be chosen for it: its control protocol, the baud
  rates and stop bits it takes, its PTT methods, its default CI-V address,
  whether it has a tuner the station may switch, its audio paths, and
  whether the board recognises it by USB identity alone. The catalog is the
  board's, so the UI offers only radios this firmware can drive.
- The **radio setup** is one record: a model from the catalog, or
  *automatic*, plus that model's serial and control choices. It is saved on
  the board (its own record beside Settings, not inside it: the radio is
  the station's hardware, not part of the ALE profile, and a profile moved
  between stations must not carry it).
- **Automatic** is today's behaviour and the default when no record is
  saved: bind by USB identity, among the models marked `usb_auto` (the
  IC-9100 and the simulator). A radio whose interface's identity is shared
  (the FT-817) is never chosen automatically.
- Choosing a model binds only a device that model accepts, with that
  model's driver and the chosen serial format. Choosing the IC-9100
  explicitly is automatic restricted to the IC-9100.
- The **binding** is what the board did with it: no radio, waiting for the
  device, bound (model, USB identity, port, the radio's control state), or
  refused (why). It is read back with the setup, so the UI shows what the
  board is actually driving.

## 3. ALE1 1.1: the proposed wire addition

Hello negotiates the version. A board that implements this selects 1.1 when
the PC's range includes it, and otherwise 1.0, which is unchanged: a 1.0 PC
never sees the new operations, field IDs or capability entries. A 1.1 PC
that talks to a 1.0 board sees no radio operations in Capabilities and
shows no radio choice.

~~~text
RadioModel = model:u16, name:T(31), protocol:u8,
             bauds:V(4,u32), default_baud:u32,
             stop_bits:u8, default_stop_bits:u8,
             ptt_methods:u8, civ_address:O(u8),
             tuner:b, audio_paths:u8, usb_auto:b               // <=65
RadioSetup = model:u16, baud:u32, stop_bits:u8, ptt:u8,
             civ_address:O(u8), use_tuner:b, audio_path:u8      // 11..12
RadioRecord = revision:u64, setup:RadioSetup                    // <=20
RadioBinding = state:u8, model:u16, usb_vid:u16, usb_pid:u16,
               port:u8, radio_state:u8, reason:T(63)            // <=74
RadioInfo = catalog:V(8,RadioModel), saved:O(RadioRecord),
            binding:RadioBinding, apply_available:b,
            apply_inhibit:u16                                   // <=619
~~~

`apply_available` and `apply_inhibit` are ApplyRadio's availability, as an
ActionState carries it (inhibit 0 iff available; 12 busy while receive,
scan or a transmission runs, 10 runtime_fault with no storage). ApplyRadio
is not in the Snapshot's actions list, so a 1.0 Snapshot is unchanged.

| ID / operation | Request payload | Preconditions | Max | completed body |
|---|---|---|---:|---|
| 0040 ReadRadio | empty | session | 0 | RadioInfo |
| 0041 ApplyRadio | scope:Scope, setup:RadioSetup | E; receive off, scan stopped, no transmission | 52 | empty; the setup saved durably and handed to the radio service, which rebinds. The new binding is read with ReadRadio |

Enums (numbers not listed are reserved):

- `model`: 0 automatic, 1 Icom IC-9100, 2 Yaesu FT-817, 3 RT1170 radio
  simulator (waveform-generator-full's radio build). New radios take new
  numbers; a number is never reused.
- `protocol`: 1 Icom CI-V, 2 Yaesu CAT (five-byte blocks).
- `stop_bits` in a model: a bitset, bit 0 one stop bit, bit 1 two; in a
  setup: 1 or 2. Data bits are 8 and parity none for every model.
- `ptt_methods`: a bitset, bit 0 CAT (keyed by command, confirmed by
  read-back). In a setup, `ptt` is 0 CAT. RTS and DTR keying are reserved
  (bits 1 and 2, values 1 and 2): no model offers them until the serial
  link has a control-line seam that keeps both lines low at open.
- `audio_paths`: a bitset, bit 0 the radio's own (the IC-9100's USB audio,
  the simulator's), bit 1 the data jack (the FT-817 in DIG mode), bit 2 the
  microphone jack (the FT-817 in USB mode). In a setup, `audio_path` is the
  bit number.
- `RadioBinding.state`: 0 no radio, 1 waiting for its device, 2 bound,
  3 refused. `radio_state` is the bound radio's control state: 0
  disabled, 1 disconnected, 2 preparing, 3 transmitting, 4 restoring,
  5 receive, 6 fault, 7 unknown (radio-control-full's
  `RadioControlState`, in the firmware's `RadioState_t` order). `reason` says why it is waiting or refused, empty
  when bound.

Rules:

- A setup is valid when its model is 0 or in the catalog, and, for a
  catalog model, its baud is one of the model's, its stop bits one the
  model allows, its PTT one it offers, its audio path one it has,
  `use_tuner` is false unless the model has a tuner, and `civ_address` is
  present (0x01..0xDF) exactly when the protocol is CI-V. For model 0 the
  other fields must be zero and `civ_address` absent. An invalid setup is
  rejected/invalid with FieldErrors: 27 radio.model, 28 radio.baud,
  29 radio.stop_bits, 30 radio.ptt, 31 radio.civ_address, 32 radio.tuner,
  33 radio.audio_path.
- ApplyRadio is an ordinary mutation (accepted, then completed). It is
  refused busy while receive is on, a scan runs or a transmission may be in
  progress, with the inhibit reason. The record is written to the board's
  storage first (two slots, the header last, read back); completed means it
  is saved and handed over. A failed save leaves the previous record in
  force and answers failed.
- The radio service applies a new setup by ending the old binding through
  its checked unkey, closing the radio's ports, and binding the mounted
  devices again under the new setup. While it does, Snapshot shows the
  radio not ready, as when a radio is unplugged.
- Cold boot loads the saved setup before the radio service binds anything
  (it waits for it); a missing or corrupt record is automatic.
- The revision starts at 1 and increments with every applied setup.
- A config_change event is published when a setup is applied (its body is
  unchanged; the PC rereads ReadRadio). No new event kind.

## 4. The firmware

- `common/include/link/radio_select.hpp`: the seam between the control
  role (the ALE endpoint, which owns the record) and the io role's radio
  service (which owns the radio). The radio service attaches it, as it
  attaches the radio tuner; the control role reads the catalog and the
  binding through it and hands over a setup.
- The radio service keeps the catalog (one table: the identities each model
  accepts, its protocol, serial choices and default CI-V address) and binds
  a mounted serial port under the setup in force. It holds every binding
  until the first setup arrives (the control role sends the saved one, or
  automatic, at start).
- `radio_civ.cpp` holds whichever driver the model needs
  (radio-control-full's `IcomCiv` or `YaesuFt817`) behind
  `radio_control::Radio&`; `ChannelControl` and the station's tuner are
  unchanged.
- The port is configured with the setup's baud and stop bits (8 data bits,
  no parity, DTR and RTS low).
- `services/ale_station/radio_store.*`: the saved record, two one-block
  slots after the Settings slots on the same partition.
- `ale1_probe.py --radio`: reads RadioInfo and applies a setup.

## 5. modem-terminal (for its implementer)

- Codec: the records and operations above, offered in Hello as 1.1.
- Provider: ReadRadio after the Snapshot when the board lists 0040;
  ApplyRadio from the Radio page; a config_change prompts a reread.
- UI: when the station is Remote and the board lists 0040, the Settings
  page's Radio combo is filled from the board's catalog instead of the PC's
  models, and each field (baud, framing, PTT, CI-V address, tuner, audio
  path) offers only what the chosen model allows, as the PC's page already
  does from `RadioModelChoice`. Apply is available only while the station is
  stopped (the board's rule), and the page shows the binding: the model and
  USB identity bound, waiting, or refused and why.
