# How LOOPØ finds its last minute of data

Pyrite ran the [unchanged E8 release image](../../firmware/ready-to-flash/band.hex) on its partial Apollo4 Blue Plus model. These animations condense four simulated boots and one separate host test. The wristband drawing is illustrative. No physical device, radio traffic or Ambiq Cooper firmware was involved.

## Boot with two different flash IDs

![A grid fills as the band scans 2,048 sectors. A different flash ID receives no log reads during the recorded interval.](boot.gif)

Each square represents one 4 KiB sector. The firmware checks the first five 20-byte record slots in each empty sector. With the expected JEDEC ID, that adds up to 10,240 reads. With the other ID, the firmware requests status and identification only during the 1.2-second capture. The two setups differ in peripheral coverage and run length, so this comparison describes the captured windows.

## One bit changes which record survives

![Four bad CRCs leave a valid fifth slot. Five bad CRCs make the scan miss slot six. The host test then shows the sector erase.](recovery.gif)

Start with an erased 8 MiB NOR and write six valid records in sector zero. Flip the low bit of the stored checksum in each of the first four records. In the second case flip that bit in the fifth record too. The sixth record remains identical and valid in both inputs.

| Input | Release HEX during boot | Separate host test on the next append |
| --- | --- | --- |
| Four damaged CRCs | Reads slot six at byte 100 | Writes at byte 120 and keeps slot six |
| Five damaged CRCs | Never reads byte 100 | Erases sector zero and writes at byte zero |

The [scan loop](../../firmware/core/lp0_core.c#L225-L264) stops searching a sector after five consecutive invalid records at its start. If the scan finds no valid record anywhere, the next index stays at zero. The [writer](../../firmware/core/lp0_core.c#L265-L284) erases a sector before filling its first slot. The test shows a specific recovery failure under synthetic corruption. Its frequency on a physical band is unknown.

## Capture setup

- Pyrite revision `1594c00ce`, Cortex-M4F, [LOOPØ 0.12.0](https://github.com/Het-Bhavsar/loop0/tree/6735e75e99d6ffefc7ab9b74529675c93b73ce2e), SHA-256 of `band.hex` equal to `53199c6b9ea5b40467f90479b080cd613f46e608af93b533fa08aad4457dcc1e`.
- IOM0 selects a scripted NOR on GPIO74. The boot and recovery cases use W25Q64JW-IQ, ID `EF 60 17`. The mismatch uses W25Q128JV, ID `EF 40 18`. IOM2 has a NAND peer and IOM5 a battery gauge.
- The 6.9-second empty-flash boot also includes a motion sensor on IOM1 and temperature, charger, LED and haptic register models on IOM5. It produces 101 motion reads. The ID mismatch and the two 1.8-second recovery cases use the smaller setup.
- [Trace summary](scan.csv) lists virtual seconds. The read count comes from IOM0 FIFO writes at `0x4005010C` with opcode `03`. The word `0x64000003` sends bytes `03 00 00 64`, a read at byte 100. All four captures contain zero writes to the IOM4 radio command register at `0x40054120`.

## Reproduce the append locally

Run from the repository root with a C compiler. This host-only check links the original storage implementation and uses the project's [RAM flash](../../firmware/tests/sim.h). It neither builds nor flashes the band image. The assertions reproduce the observed behavior, so a future fix should change the second outcome.

```sh
cc -O1 -Ifirmware/core -Ifirmware/tests sim/storage/recovery.c \
  firmware/core/lp0_core.c firmware/core/lp0_raw.c -lm -o /tmp/loop0-recovery
/tmp/loop0-recovery
```

```text
4 damaged CRCs, write offset 120, erases 0, slot 6 retained
5 damaged CRCs, write offset 0, erases 1, slot 6 erased
```
