/*
 * Adafruit nRF52 Bootloader board for the Couch Clicker Atomic 2 PCB
 * (boards/arm/cca_pcb). See docs/bootloader.md.
 *
 * The board has no LED and no button wired to the SoC, so the bootloader
 * defines neither and drives no GPIO. It starts its UF2 drive when the
 * firmware asks for it (ZMK's &bootloader leaves 0x57 in GPREGRET) or when
 * there is no valid firmware.
 */

#ifndef CCA_PCB_H
#define CCA_PCB_H

/*
 * The battery is VDDH, so REG0 makes VDD. Program the same 3.0 V as the
 * firmware's board.c does, the displays' supply. Whichever runs first on an
 * erased UICR programs it; the other then leaves it alone.
 */
#define UICR_REGOUT0_VALUE UICR_REGOUT0_VOUT_3V0

/* Both DC/DC inductors are fitted: L1 for REG0, and REG1's inside the module. */
#define ENABLE_DCDC_0 1
#define ENABLE_DCDC_1 1

#define LEDS_NUMBER 0

#define BLEDIS_MANUFACTURER "Couch Clicker"
#define BLEDIS_MODEL        "Couch Clicker Atomic 2"

/*
 * pid.codes test VID/PID. It is not unique and must not be used outside
 * test environments: get a PID for this board before units are distributed.
 * A UF2 bootloader update is only accepted if it carries the same VID/PID.
 */
#define USB_DESC_VID          0x1209
#define USB_DESC_UF2_PID      0x0001
#define USB_DESC_CDC_ONLY_PID 0x0001

#define UF2_PRODUCT_NAME "Couch Clicker Atomic 2"
#define UF2_VOLUME_LABEL "CCA2BOOT"
#define UF2_BOARD_ID     "nRF52840-CCA2-v1"
#define UF2_INDEX_URL    "https://github.com/retsyx/CouchClickerAtomic2"

#endif // CCA_PCB_H
