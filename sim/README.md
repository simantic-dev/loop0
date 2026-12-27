# Run LOOPØ over encrypted BLE

This [Simantic](https://simantic.com) scenario boots the [E8 band image](../firmware/ready-to-flash/band.hex) from [Het Bhavsar’s release](https://github.com/Het-Bhavsar/loop0/tree/6735e75e99d6ffefc7ab9b74529675c93b73ce2e). Two more simulated CPUs run Zephyr 4.5.1. One handles the radio for the band. The other plays the role of a phone.

```text
       LOOPØ                   BLE controller                  BLE central
    Apollo4 Plus                 nRF52840                       nRF52840
      band.hex                  Zephyr raw                    Zephyr client
         │                          │                             │
         ├── IOM4 ── SPI / HCI ─────┤                             │
         │                          └──── shared BLE medium ──────┘
         ├── IOM0 ── NOR flash
         ├── IOM2 ── NAND flash
         └── IOM5 ── fuel gauge
```

## Reproduce the run

Install [Simantic](https://simantic.com) and sign in with `sim login`. Use Bash, Git, Python 3 with venv and pip, CMake, Ninja, devicetree compiler (`dtc`), `shasum` and Arm GNU Toolchain with newlib. Put `arm-none-eabi-gcc` on PATH or set `GNUARMEMB_TOOLCHAIN_PATH` to the directory containing its `bin/` folder.

```sh
git clone https://github.com/simantic-dev/loop0.git
cd loop0
sim/build.sh
sim/run.sh
```

[build.sh](build.sh) fetches pinned Zephyr sources and modules into `sim/build/` and builds only the two Nordic images. [run.sh](run.sh) checks the SHA-256 of the band HEX, runs for 12 virtual seconds and checks the UART output and advertising packets. Run it again without rebuilding. Each run prints the directory containing `console`, `frames` and the simulator recording.

For a direct run without the wrapper’s assertions, use the following command from the repository root. The peer paths resolve from `sim/`.

```sh
cd sim
sim run --scenario loop0.yaml --timeout 12 --ascii --frames ble.txt --frames-only ble
```

## Full wiring

[loop0.yaml](loop0.yaml) loads the three images and connects the radios. [band.board](band.board) and [controller.board](controller.board) define these connections.

| Connection | Behavior |
| --- | --- |
| Apollo4 IOM4 ↔ [SPI link](link.py) ↔ controller mailbox at `0x60000000` | GPIO53 signals an interrupt to the band. GPIO54 and GPIO55 drive the link’s select and reset inputs. The virtual mailbox carries packets between the CPUs. |
| [Zephyr controller](controller/main.c) ↔ [central](central/main.c) | Two simulated nRF52840 radios share the BLE medium. The central finds the service UUID, pairs at security level 2, negotiates ATT MTU 65 and subscribes. The [central configuration](central/prj.conf) limits link-layer data length to 27 bytes. |
| IOM0, GPIO74 | [W25Q64JW-IQ](peers/mspi_nor.py) supplies 8 MiB of NOR. The minute log starts empty. |
| IOM2, GPIO76 | [MT29F4G01ABBFD](peers/mt29f1g01.py) supplies NAND. The band leaves its chip select inactive, so raw storage returns `NO_SENSOR`. |
| IOM5, address `0x36` | [MAX17048](peers/max17048.py) reports a fixed 60% charge. The active-low power-good input reads low. |

The Apollo4 Plus model runs the band software for the Apollo4 Blue Plus. Zephyr replaces the proprietary Cooper radio firmware. The controller handles the boot handshake and vendor command `0xfc77`, validates the sleep settings and uses them for mailbox polling. Standard HCI commands and ACL traffic go through Zephyr. The setup approximates controller sleep timing and does not support controller updates.

## What to watch for

| Virtual time | Observed response |
| --- | --- |
| 2.034–2.036 s | The controller advertises the LOOPØ service on channels 37, 38 and 39. |
| 4.040–5.955 s | The central discovers the band, establishes encryption and confirms rejection of a bad CRC. |
| 7.002–7.023 s | The band reports protocol 7, firmware 0.12 and flags `0x11`. It refuses ECG and SpO₂ while charging, rejects an invalid stream mask, accepts UTC and starts streaming. |
| 7.025–11.006 s | Five notifications arrive. The central checks lengths, sequence numbers on responses, CRCs, link security and advancing timestamps. |

A successful run ends with `PASS encrypted Loop0 stream via Zephyr controller. Sensor fault and raw log unavailable.`

[UART capture](captures/uart.txt) · [332 BLE transmissions](captures/ble.txt) · [Animated replay](screenshots/loop0-ble.gif)

We ran `sim 0.11.10` (build `1c0b97d9`) on macOS with Arm GNU 15.2.1. The JIT and interpreter produced identical timestamped UART lines and BLE captures. To compare them, run `PYRITE_JIT=1 sim/run.sh` and `PYRITE_JIT=0 sim/run.sh` from the repository root. Compare the printed BLE hashes and the `(uart0)` lines in the two console files. Other builds may differ in timing.

The GIF plots each transmission by virtual time and channel. Green marks the controller and blue marks the central. It starts with the result, slows down the command burst and abbreviates some UART messages. The [band render](../docs/images/renders/case-hero.jpg) is by Het Bhavsar. The replay incorporates that render under [CC BY-SA 4.0](../docs/LICENSE).

## Limits

Flags `0x11` mean charging and sensor fault. GPIO76 and GPIO79 stayed high during NAND and optical front-end commands in a separate disconnected-controller trace. See the SPI configurations in [raw.c](../firmware/app/src/raw.c#L13) and [afe.c](../firmware/app/src/afe.c#L81). The simulation leaves both pins under firmware control.

The optical front end, IMU, temperature sensor, LEDs, haptics and charger IC are absent. Flash operations complete immediately. The replay demonstrates encrypted communication and firmware behavior under these inputs. It does not validate physiological readings, physical radio performance or board timing.
