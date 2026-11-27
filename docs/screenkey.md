# Waveshare 0.85" ScreenKey Module

This is a 128x128 IPS LCD (ST7735) with a mechanical key switch. The details below come from Waveshare's [module schematic](https://files.waveshare.com/wiki/0.85inch_ScreenKey_Module/0.85inch_ScreenKey_Module.pdf) and [LCD datasheet](https://files.waveshare.com/wiki/0.85inch_ScreenKey_Module/0.85inch_ScreenKey_LCD.pdf).

## Header (H2)

| Pin | Signal |
|---|---|
| 1 | RST (LCD reset) |
| 2 | PWM (backlight enable) |
| 3 | VCC (3.3 V) |
| 4, 10, 11 | GND |
| 5 | DIN (SPI MOSI) |
| 6 | SCLK |
| 7 | CS |
| 8 | DC |
| 9 | KEY |

## Power

- **VCC is the module's 3.3 V rail. There is no regulator on the module.** VCC feeds the LCD's VDD and the backlight driver directly. Never connect 5 V, even though Waveshare's spec page says "3.3V / 5V".
- **Backlight:** a PAM2804 step-down constant-current LED driver, powered from VCC. Its 5.6 Ω current-setting resistor and 0.1 V feedback voltage give about 18 mA.
- **PWM** is the PAM2804's EN input, pulled up to VCC through 10 kΩ. It is a logic input, so a GPIO drives it directly. Left floating, the backlight is on. Four modules sharing one PWM line put their pull-ups in parallel (2.5 kΩ in total).
- **KEY:** the switch shorts KEY to GND through 220 Ω, with 0.1 µF to GND. The module has no pull-up.

## Current

| Load | Current |
|---|---|
| LCD | 8 mA typical, 10 mA max |
| Backlight | About 18 mA |
| **Per module, at 3.3 V** | **About 28 mA** |
| **Four modules** | **About 110 mA** |

## Supply voltage

- **Logic:** the ST7735 reads a pin as high above 0.7 × its I/O supply, which is about 2.3 V at 3.3 V. The nRF52840's 3.0 V outputs are within that.
- **Backlight:** the LED's forward voltage is 2.9–3.1 V. From a 3.0 V supply the step-down driver is near dropout, so the backlight runs dimmer than its set current. Supply 3.3 V for full brightness.
- On the nRF52840 DK, see [nrf52840-dk-power.md](nrf52840-dk-power.md) for how the board's VDD gets its voltage.
