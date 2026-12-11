# OpenSCQ30 for iPod nano 7th generation

An unofficial port of [OpenSCQ30](https://github.com/Oppzippy/OpenSCQ30) (Soundcore headphone control) to the
iPod nano 7G, as a [NanoApps](https://github.com/nfzerox/NanoApps) app. It talks to the headphones
directly over the nano's own Bluetooth: no phone involved.

**Status: experimental.** Ported from OpenSCQ30 for every model it supports (below). Tested on real
hardware with the **Soundcore P40i (A3955)** only; the other models are checked against OpenSCQ30's
own tests (see [Tests](#tests)).


![Main](https://github.com/KawashiroDev/openscq30-nano/blob/main/screenshots/main1.png)
![EQ](https://github.com/KawashiroDev/openscq30-nano/blob/main/screenshots/eq.png)
![Settings](https://github.com/KawashiroDev/openscq30-nano/blob/main/screenshots/settings.png)

## Supported headphones

The first time you open the app with a pair connected, it asks which model it is, as OpenSCQ30 does.
The choice is remembered for those headphones (by Bluetooth address, in
`/Data/OpenSCQ30/headsets.txt` on the iPod), and **Change headset model** at the bottom of the page
picks again, also while the headphones are not connected (the screen names the current headset).

| Model | | Model | |
|---|---|---|---|
| A20i | A3948 | Life Tune Pro | A3030 |
| AeroClip | A3388 | Motion+ | A3116 |
| C30i | A3330 | P20i / P25i / R50i | A3949 |
| C50i | D1101 | P30i / R50i NC | A3959 |
| Liberty 2 Pro | A3909 | P31i | D1202 |
| Liberty 2 Pro+ | A3930 | **P40i** | **A3955** |
| Liberty 3 Pro | A3952 | Q11i | A3005 |
| Liberty 4 | A3953 | Q20i | A3004 |
| Liberty 4 NC | A3947 | R60i NC | D1202C |
| Liberty 4 Pro | A3954 | Sleep A30 | D1301 |
| Liberty 5 | A3957 | Space 2 | D1402 |
| Liberty Air 2 Pro | A3951 | Space A40 | A3936 |
| Life 2 Neo | A3033 | Space One | A3035 |
| Life A2 NC | A3935 | Space One Pro | A3062 |
| Life Dot 2 NC | A3931 | Space Q45 | A3040 |
| Life Dot 2S | A3926 | Sport X20 | A3968 |
| Life Note 3 | A3933 | V20i | A3876 |
| Life Note 3S | A3945 | Vortex | A3031 |
| Life P2 Mini | A3944 | | |
| Life P3 | A3939 | | |
| Life Q30 | A3028 | | |
| Life Q35 | A3027 | | |
| Life Tune | A3029 | | |

## What it does

The main page has the battery, sound modes and device info; the equalizer and the other settings
each have their own page. It shows what the chosen model has, in OpenSCQ30's terms:

- Battery (per earbud and case, with charging state), firmware versions, serial number
- Sound modes: ANC / Normal / Transparency and each model's noise canceling options (adaptive,
  scenes, manual strength, transportation mode, wind noise reduction, ...)
- Equalizer: the model's presets, and a custom curve (drag a slider; tenths of a dB where the model
  has them, the dynamic range compression OpenSCQ30 applies to models that need it)
- The model's switches and options: touch tone, auto power off, dual connections, LDAC, volume limit,
  gaming mode, wearing detection, sound mode cycle, immersive experience, ...

Not ported yet: button remapping (single/double/long press actions), HearID, spatial audio, the
Space 2's 3D surround, the Sleep A30's sleep controls, the Liberty 2 Pro's equalizer, case
settings, ambient sound prompts and "find device". Those settings are simply not shown.

## How it works

The nano's firmware only does A2DP/AVRCP and has no RFCOMM (Bluetooth serial), which is what Soundcore
headphones use. [n7airpods](https://github.com/danfragoso/n7airpods) found that the firmware's internal
L2CAP routines can open a channel to any PSM. NanoApps (1.1.5 and later) builds a general Bluetooth
serial link for apps on them ([`sdk/hb_bt.h`](https://github.com/nfzerox/NanoApps/blob/main/sdk/hb_bt.h):
SDP lookup and an RFCOMM client), and this app speaks the Soundcore protocol over it:

```
 app/openscq30/scq_app.c   LVGL page built from the model's settings; headset picker; taps → packets
 proto/scq_link            Soundcore conversation: requests, OpenSCQ30's 500/1000/1500 ms ack/retry
 proto/scq_device          state packets → settings, changes → packets (incl. step-by-step sound modes)
 proto/scq_models          every model: state layout, settings, commands (from OpenSCQ30's modules)
 proto/scq_proto           framing, checksums, equalizer DRC
        │ hb_bt_api_t (open / poll / write / read)
 NanoApps resident         Bluetooth serial link: SDP → RFCOMM over the firmware's L2CAP channels
```

## Tests

`make test` runs, on a PC:

- **every model against OpenSCQ30's own device tests** (`tests/openscq30_cases.c`, extracted from
  its Rust test code by `tools/extract_tests.py`): the state packets it parses and the values it
  expects, and the exact packets it expects for each settings change (359 values, 37 changes);
- framing, stream reassembly, and the DRC math against OpenSCQ30's floating-point version
  (200k inputs);
- the Soundcore conversation against a simulated headset: state, settings, acknowledgements, resends,
  a silent device, a busy link, models with extra requests or no checksums, the wrong model.

`make ui` runs the app itself on a PC (NanoApps' LVGL, a fake Bluetooth link answering with each
model's test packets) and taps through it: the picker, every switch and option, the equalizer,
changing model, reconnecting, a new headset and a silent one. Screenshots go to `build/ui/`. It
needs the NanoApps checkout `./install.sh --build-only` makes.

The Bluetooth layers under the app (SDP, RFCOMM, the firmware's "not ready" writes) are tested in
NanoApps (`tools/test_bt_link.py`).

## Requirements

- iPod nano 7G, firmware 1.1.2, with [NanoApps 1.1.5 or later](https://github.com/nfzerox/NanoApps#download-and-install-nanoapps)
  installed
- Linux or macOS with `git`, `make`, `python3`, `arm-none-eabi-gcc`, a host C compiler, and the
  tools NanoApps' `./start deps` installs (Rust/cargo is needed for app packaging)

## Install

```sh
./install.sh --build-only   # tests + build, writes nothing to the iPod
./install.sh                # also installs the app on the connected iPod
```

Then unplug the iPod, connect your headphones in Settings › Bluetooth, open **OpenSCQ30**, and choose
the model. To remove the app, delete `Apps/OpenSCQ30.nanoapp` from the iPod.

If you installed an earlier version of this port, it replaced NanoApps' resident with a patched one.
Installing NanoApps 1.1.5 or later puts the official resident back (it has the same Bluetooth
serial API); `install.sh` no longer touches the resident.

## Troubleshooting

The app's ABOUT card shows the RFCOMM channel and packet counters. `./start trace` in `.nanoapps/`
shows the resident's `BT*` lines: `BTOPENR` (channel open result), `BTPH` (phase, error<<16 | detail).

| Message | Meaning |
|---|---|
| Update NanoApps | the iPod's NanoApps is older than 1.1.5 (no Bluetooth serial API) |
| No headphones | nothing is connected for audio: connect the headphones in Bluetooth settings first |
| offer no Soundcore controls | SDP found neither the Soundcore service nor a serial port |
| Another connection is using the control channel | the firmware already holds an RFCOMM session to this device |
| No answer ... Is X the right model? | the channel opened but nothing replied: check the model |
| ... not as a X does | the reply does not fit the chosen model: choose another |
| The serial number suggests ... | most serials start with the model number; a hint that the chosen model may be wrong |

The app tries three times per headset connection, then waits for **Try Again**. Leaving the app closes
the link after about five seconds.

## Regenerating from OpenSCQ30

`tests/openscq30_cases.c`, `tests/fixtures_a3955.h` and `proto/scq_presets.c` are generated from an
OpenSCQ30 checkout:

```sh
make cases presets fixtures OPENSCQ30=/path/to/OpenSCQ30
```

`proto/scq_models.c` is written by hand from OpenSCQ30's `lib/src/devices/soundcore/<model>` modules;
the generated test cases are what keeps it honest.

## Credits and license

- [OpenSCQ30](https://github.com/Oppzippy/OpenSCQ30) by Oppzippy (GPL-3.0): the protocol and device
  definitions this ports.
- [n7airpods](https://github.com/danfragoso/n7airpods) by danfragoso (MIT): the firmware addresses,
  the channel-table layout, and the safety rules for Bluetooth on the nano.
- [NanoApps](https://github.com/nfzerox/NanoApps) (MIT): the platform, the SDK and the Bluetooth
  serial API.

Because it is derived from OpenSCQ30, this project is GPL-3.0-or-later (see `LICENSE`).
Not affiliated with Anker/Soundcore or Apple.
