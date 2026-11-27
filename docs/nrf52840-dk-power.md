# nRF52840 DK power

## GPIO voltage

Every nRF52840 GPIO runs at the SoC's VDD. On the DK, switch SW9 ("nRF power source") decides what that voltage is:

| SW9 | SoC supply mode | VDD |
|---|---|---|
| VDD (default) | Normal voltage | About 3.0 V, from the DK's fixed 3 V buck regulator |
| USB or Li-Po | High voltage (VDDH) | Set by the SoC's REG0 from `UICR.REGOUT0`. **1.8 V while REGOUT0 is unprogrammed.** |

In the USB and Li-Po positions, the DK's own VDD rail comes from a regulator that follows the SoC's VDD, so it is also 1.8 V by default.

The ScreenKeys don't work at 1.8 V (see [screenkey.md](screenkey.md)). Use SW9 = VDD, or program REGOUT0.

To check a running board:

```sh
nrfutil device x-read --direct --address 0x40000640 --bytes 4  # POWER.MAINREGSTATUS: 1 = high-voltage mode
nrfutil device x-read --direct --address 0x10001304 --bytes 4  # UICR.REGOUT0: 0xFFFFFFFF = unprogrammed (1.8 V)
```

### Setting REGOUT0

- Zephyr has no devicetree property for REGOUT0. `zephyr/boards/nordic/nrf52840dongle/board.c` writes it in `board_early_init_hook()`: in high-voltage mode, if REGOUT0 still holds its default, it programs 3.0 V and resets once.
- A full chip erase or recover clears UICR, which brings back 1.8 V. The firmware approach survives this; a one-time write over J-Link doesn't.
- REG0 needs headroom above its output. On a Li-Po, 3.0 V is safer than 3.3 V.

## Supply chain and current

With SW9 at VDD, power flows from 5 V into a 5 V boost regulator, then the fixed 3 V buck, which makes VDD. The 5 V can come from J2 (interface USB), J3 (nRF USB), a Li-Po (J6 or P27) or VIN on P20.

- Nordic publishes no external current budget for the header's VDD pins.
- A Nordic forum reply puts the 5 V boost (XC9131, from reading the schematic) at 500 mA. The 3 V buck's rating isn't documented. Check the PCA10056 schematic before relying on a number.
- In high-voltage mode, the nRF52840 allows at most 25 mA of external current from its own VDD pin, with TX power at 4 dBm or less.

Not verified:

- Whether the Arduino header's VDD/3V3 pin is on the DK's VDD net. The guide shows this only in a figure.
- Whether J3 alone powers the board with SW9 at VDD. The guide lists J3 as a 5 V boost source.

## Sources

- [nRF52840 DK guide: Power supply](https://docs.nordicsemi.com/r/bundle/ug_nrf52840_dk/page/ug/dk/hw_power_supply.html)
- [nRF52840 DK guide: nRF power source (SW9)](https://docs.nordicsemi.com/r/bundle/ug_nrf52840_dk/page/ug/dk/power_source.html)
- [nRF52840 DK guide: VDD power sources](https://docs.nordicsemi.com/r/bundle/ug_nrf52840_dk/page/ug/dk/vdd_power_sources.html)
- [nRF52840 DK guide: 5 V power sources](https://docs.nordicsemi.com/r/bundle/ug_nrf52840_dk/page/ug/dk/5v_power_sources.html)
- [DevZone: max current nRF52840-DK sourced from VDD pins](https://devzone.nordicsemi.com/f/nordic-q-a/66865/max-current-nrf52840-dk-sourced-from-vdd-pins)
- [DevZone: nRF52840 VDD output current maximum (REG0)](https://devzone.nordicsemi.com/f/nordic-q-a/66975/nrf52840-vdd-output-current-maximum-reg0-dcdc)
