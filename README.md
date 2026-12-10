# OpenSCQ30 for iPod nano 7th generation

A port of [OpenSCQ30](https://github.com/Oppzippy/OpenSCQ30) (Soundcore headphone control) to the
iPod nano 7G, as a [NanoApps](https://github.com/nfzerox/NanoApps) app. It talks to the headphones
directly over the nano's own Bluetooth: no phone involved.

**Status: experimental.** Supports the **Soundcore P40i (A3955)** only. Works on an iPod nano 7G with a P40i.

## What it does

- Battery: left, right (with charging), and case
- Noise control: ANC / Normal / Transparency
  - ANC: Adaptive (weak / medium / strong), Multi-scene (transport / outdoor / indoor), Manual (1–5)
  - Transparency: fully transparent / vocal mode
  - Wind noise reduction
- Equalizer: all 22 Soundcore presets, plus a custom 8-band EQ (±6 dB)
- Immersive experience: off / gaming / movie
- Touch tone, low battery prompt, dual connections, auto power off (10/20/30/60 min), volume limit
- Firmware versions and serial number

## How it works

The nano's firmware only does A2DP/AVRCP and has no RFCOMM (Bluetooth serial), which is what Soundcore
headphones use. [n7airpods](https://github.com/danfragoso/n7airpods) found that the firmware's internal
L2CAP routines can open a channel to any PSM, and used them for AirPods. On top of those routines,
NanoApps' resident provides a general Bluetooth serial link for apps (`sdk/hb_bt.h`: SDP lookup and an
RFCOMM client), and this app speaks the Soundcore protocol over it:

```
 app/openscq30/scq_app.c   LVGL page: shows the state, turns taps into packets
 proto/scq_link            Soundcore conversation: state request, OpenSCQ30's 500/1000/1500 ms ack/retry
 proto/scq_proto           P40i packets: framing, state parsing, set commands, EQ with DRC
        │ hb_bt_api_t (open / poll / write / read)
 NanoApps resident         Bluetooth serial link: SDP → RFCOMM over the firmware's L2CAP channels
```

The Bluetooth serial API is proposed to NanoApps upstream ([nfzerox/NanoApps#24](https://github.com/nfzerox/NanoApps/pull/24)). Until a NanoApps release includes it,
`install.sh` adds it to the resident with `integration/nanoapps-hb_bt.patch`.

## Tests

`make test` runs, on a PC:

- the P40i state packets and EQ packets from OpenSCQ30's own tests (byte-for-byte, extracted by
  `tools/extract_fixtures.py`), and the DRC math against OpenSCQ30's floating-point version (200k inputs);
- the Soundcore conversation against a simulated headset: state, settings, acknowledgements, resends,
  a silent device, a busy link.

The Bluetooth layers under it (SDP, RFCOMM, the firmware's "not ready" writes) are tested in NanoApps
(`tools/test_bt_link.py`) against a simulated device.

## Requirements

- iPod nano 7G, firmware 1.1.2, with [NanoApps](https://github.com/nfzerox/NanoApps#download-and-install-nanoapps) installed
- Linux or macOS with `git`, `make`, `python3`, `arm-none-eabi-gcc`, a host C compiler, and the
  tools NanoApps' `./start deps` installs (Rust/cargo is needed for app packaging)

## Install

```sh
./install.sh --build-only   # tests + build, writes nothing to the iPod
./install.sh                # also replaces NanoApps' resident and installs the app (the iPod restarts)
```

Then unplug the iPod, connect the P40i in Settings › Bluetooth, and open **OpenSCQ30**.
To go back to NanoApps' own resident: `./install.sh --restore-stock`. To remove the app, delete
`Apps/OpenSCQ30.nanoapp` from the iPod.

## Troubleshooting

The app's ABOUT card shows the RFCOMM channel and packet counters. `./start trace` in `.nanoapps/`
shows the resident's `BT*` lines: `BTOPENR` (channel open result), `BTPH` (phase, error<<16 | detail).

| Message | Meaning |
|---|---|
| Resident needed | the iPod's resident has no Bluetooth serial API: run `./install.sh` |
| No headphones | nothing is connected for audio: connect the P40i in Bluetooth settings first |
| offer no Soundcore controls | SDP found neither the Soundcore service nor a serial port |
| Another connection is using the control channel | the firmware already holds an RFCOMM session to this device |
| No answer | the channel opened but nothing replied to the state request |

The app tries three times per headset connection, then waits for **Try Again**. Leaving the app closes
the link after about five seconds.

## Using it next to n7airpods

Until NanoApps includes the Bluetooth serial API, both projects patch NanoApps' resident and add a
field at the same spot in `sdk/hb_shared.h`, so their patches don't apply on top of each other as-is.

## Adding more Soundcore models

`proto/scq_proto.c` covers the A3955 state layout. Other models use different layouts and command
sets; their definitions are in OpenSCQ30's `lib/src/devices/soundcore/<model>`. The link
(`proto/scq_link.c`) and the Bluetooth layers are model-independent.

## Credits and license

- [OpenSCQ30](https://github.com/Oppzippy/OpenSCQ30) by Oppzippy (GPL-3.0): the protocol this ports.
- [n7airpods](https://github.com/danfragoso/n7airpods) by danfragoso (MIT): the firmware addresses,
  the channel-table layout, and the safety rules for Bluetooth on the nano.
- [NanoApps](https://github.com/nfzerox/NanoApps) (MIT): the platform and SDK.
  `integration/nanoapps-hb_bt.patch` is a change to NanoApps and is MIT-licensed like it.

Because it is derived from OpenSCQ30, this project is GPL-3.0-or-later (see `LICENSE`), except
`integration/nanoapps-hb_bt.patch` (MIT).
Not affiliated with Anker/Soundcore or Apple.
