# Couch Clicker Atomic 2

The fancy keyboard for your couch.

Couch Clicker Atomic 2 is a Bluetooth, mechanical key, home theater remote control designed for use with [Amity](https://github.com/retsyx/amity) - home theater control over HDMI-CEC that works! (really)

## Using Couch Clicker Atomic 2

Couch Clicker Atomic 2 works with Amity like any other compatible remote. To read more about Amity and its operation, visit the [Amity page](https://github.com/retsyx/amity).

To clear Couch Clicker Atomic 2's Bluetooth pairing and to re-pair, press and hold the `Power` and `Volume Up` buttons for 6 seconds.

To reset Couch Clicker Atomic 2, press and hold the `Power` and `Mute` buttons for 6 seconds.

## Hardware

TBD

## Firmware

### ZMK

Download the ZMK firmware image from TBD.

When the remote is fully assembled in the case, to update the firmware, the remote must be reset to the bootloader. Press and hold the `Power`, `Select` and `Back` buttons for 10 seconds to reset to the bootloader.

Couch Clicker Atomic 2 ZMK code is licensed under the [MIT license](MIT-LICENSE.md).

### Bootloader

The PCB takes the [Adafruit nRF52 Bootloader](https://github.com/adafruit/Adafruit_nRF52_Bootloader), release 0.11.0. It is installed once over SWD. After that, firmware is installed by copying `zmk.uf2` to the USB drive the bootloader presents. [docs/bootloader.md](docs/bootloader.md) has the flash layout and the install and update steps.

#### Ready-made

One binary in Adafruit's [0.11.0 release](https://github.com/adafruit/Adafruit_nRF52_Bootloader/releases/tag/0.11.0) fits the PCB unchanged: `feather_nrf52840_express_bootloader-0.11.0_s140_6.1.1.hex`. This is checked against the schematic, not yet on hardware:

- The pins it drives or reads (P0.10, P0.16, P1.02, P1.10, P1.14 and P1.15) are not connected on the PCB.
- It starts the firmware at 0x26000, where the firmware is linked.
- It leaves the supply voltage setting alone. The firmware sets it to 3.0 V on its first start.

With it, the bootloader's drive is named `FTHR840BOOT` and carries Adafruit's USB ID for the Feather. Nearly all the release's other nRF52840 binaries drive or read pins this PCB uses, so don't substitute one without checking its `board.h` against the schematic.

#### Building our own

This is needed for a USB ID and drive name of our own, which are fixed in the binary. The board definition is in [other/bootloader/cca_pcb](other/bootloader/cca_pcb). It drives no pins, names the drive `CCA2BOOT`, sets the supply to 3.0 V itself, and for now carries pid.codes' test USB ID (0x1209/0x0001), which is for in-house use only.

1. Install the [Arm GNU Toolchain](https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads) 12.3.Rel1, the version the bootloader's releases are built with: download the `arm-none-eabi` archive for the host, unpack it and put its `bin` directory on the `PATH`. The toolchain that builds ZMK can't build the bootloader.
2. Have git, make and python3 with the `intelhex` package (`pip3 install intelhex`).
3. Set the USB ID and the names in `other/bootloader/cca_pcb/board.h`.
4. Run `other/bootloader/build.sh DIR`. It clones the bootloader's source into `DIR`, adds the board and builds `cca_pcb_bootloader-0.11.0_s140_6.1.1.hex`.
5. Install that file over SWD, which erases the chip, then copy `zmk.uf2` to the drive.

A bootloader replaces itself from a `.uf2` file only if the new one has the same USB ID. Moving from the ready-made binary to our own, or to a new USB ID, therefore goes over SWD again.
