# Bootloader

The PCB (`cca_pcb`) runs the [Adafruit nRF52 Bootloader](https://github.com/adafruit/Adafruit_nRF52_Bootloader) 0.11.0. In bootloader mode the remote is a USB drive named `CCA2BOOT`, and copying a `.uf2` file to it installs the firmware. The board definition for the bootloader's build is in [other/bootloader/cca_pcb](../other/bootloader/cca_pcb). The DK prototype has no bootloader.

ZMK's `&bootloader` behavior reboots with 0x57 in `GPREGRET`, which is this bootloader's request for its UF2 drive, and the ZMK build makes `zmk.uf2` for it. ZMK v0.3 leaves MCUboot out of its west manifest, and MCUboot would need signed images and a different reboot request.

## Flash layout

| Address | Size | Contents |
|---|---|---|
| 0x00000 | 4 KB | MBR |
| 0x01000 | 148 KB | S140 SoftDevice. Only the bootloader's BLE DFU could use it; ZMK doesn't. |
| 0x26000 | 600 KB | Firmware (`code_partition`) |
| 0xbc000 | 144 KB | ScreenKey images |
| 0xe0000 | 48 KB | Unused. A UF2 update of the bootloader itself is staged at 0xe0000-0xea000. |
| 0xec000 | 32 KB | Settings: pairings and the like |
| 0xf4000 | 48 KB | Bootloader, its configuration and settings pages. Write-protected while the firmware runs. |

The bootloader writes only the pages a UF2 file covers, so the images and settings survive firmware updates.

## Updating the firmware

1. Connect the remote to a computer over USB.
2. Hold `Power`, `Back` and `Select` for 10 seconds. The `CCA2BOOT` drive appears.
3. Copy the firmware (`zmk.uf2`, or `cca_pcb-zmk.uf2` from the GitHub build) to the drive. The drive goes away and the remote restarts with the new firmware. macOS may complain that the drive wasn't ejected; that's expected.

`west flash` does step 3 for a local build, once the drive is there.

Without a USB host, the bootloader returns to the firmware after 3 seconds. It also returns when USB is unplugged. With no valid firmware, it stays in bootloader mode.

## Building the bootloader

```sh
other/bootloader/setup.sh
other/bootloader/build.sh
```

`setup.sh` is run once. It fetches the [Arm GNU Toolchain](https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads) 12.3.Rel1, which the bootloader's releases are built with, a Python environment with `intelhex`, and the bootloader's source. All of it goes into `other/bootloader/build`, which git ignores, and nothing is installed elsewhere. It needs git, curl and python3. The `arm-zephyr-eabi-gcc` in nRF Connect's toolchain won't do: it has no newlib-nano.

`build.sh` needs make. It adds the board to that source, with the USB ID and drive name from [other/bootloader/custom.conf](../other/bootloader/custom.conf), and builds into `other/bootloader/build`:

- `cca_pcb_bootloader-0.11.0_s140_6.1.1.hex`: MBR, SoftDevice and bootloader, for SWD.
- `update-cca_pcb_bootloader-0.11.0_nosd.uf2`: replaces an installed bootloader through its own drive. It is accepted only by a bootloader with the same USB VID/PID.

## Installing the bootloader

This is done once per board, over SWD through the Tag-Connect, with a J-Link (the DK's debug out works):

```sh
nrfutil device recover   # only if the SoC reports access port protection
nrfutil device program --firmware cca_pcb_bootloader-0.11.0_s140_6.1.1.hex \
    --options chip_erase_mode=ERASE_ALL,verify=VERIFY_READ,reset=RESET_SYSTEM
```

The erase clears everything, images and pairings included. On first start the bootloader programs UICR and resets: `REGOUT0` to 3.0 V (as the firmware's `board.c` would), P0.18 as the reset pin, and P0.09/P0.10 as GPIO. Those three pins are unconnected on the PCB. With no firmware yet, the `CCA2BOOT` drive appears when USB is connected; copy `zmk.uf2` to it.

## Firmware over SWD

`west flash -r jlink` writes only the firmware's pages and keeps the bootloader. `west flash -r nrfjprog` also erases UICR, and with it the bootloader's start address: the firmware still starts, but `&bootloader` only resets it until the bootloader is installed again. With `nrfutil device program`, pass `chip_erase_mode=ERASE_RANGES_TOUCHED_BY_FIRMWARE`.

The board has no reset button, so a firmware that can't reach `&bootloader` can only be replaced over SWD.

## Notes

- The USB VID/PID, 0x1209/0x0001, is pid.codes' test PID, for in-house testing only. Units that leave the house need a PID of their own in `other/bootloader/custom.conf`.
- Other boards' bootloaders drive LED and button pins, and nearly all of them use pins this board uses: the nice!nano's LED pin is this board's I2C SDA. The README names the one stock binary that fits.

Not verified on hardware yet. Checked offline: the firmware is linked at 0x26000, `zmk.uf2` has family 0xada52840 and covers only the firmware's pages, and the bootloader builds with this board definition.
