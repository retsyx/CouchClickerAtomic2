/*
 * The module's VDDH is the battery, so REG0 makes VDD, and with it every GPIO
 * level. REG0's output is set by UICR.REGOUT0 and is 1.8 V until that is
 * programmed, which is too low for the displays' inputs: they run from the
 * 3.0 V VSCREEN rail. Program 3.0 V once, then reset for it to take effect.
 * A chip erase clears UICR; the next boot programs it again. The bootloader
 * (other/bootloader) programs the same value, and usually runs first.
 */

#include <zephyr/init.h>

#include <hal/nrf_power.h>

static void nvmc_wait(void)
{
	while (NRF_NVMC->READY == NVMC_READY_READY_Busy) {
	}
}

static int cca_pcb_regout0_init(void)
{
	const uint32_t vout = NRF_UICR->REGOUT0 & UICR_REGOUT0_VOUT_Msk;

	if (nrf_power_mainregstatus_get(NRF_POWER) != NRF_POWER_MAINREGSTATUS_HIGH ||
	    vout != (UICR_REGOUT0_VOUT_DEFAULT << UICR_REGOUT0_VOUT_Pos)) {
		return 0;
	}

	NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Wen << NVMC_CONFIG_WEN_Pos;
	nvmc_wait();
	NRF_UICR->REGOUT0 = (NRF_UICR->REGOUT0 & ~UICR_REGOUT0_VOUT_Msk) |
			    (UICR_REGOUT0_VOUT_3V0 << UICR_REGOUT0_VOUT_Pos);
	nvmc_wait();
	NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Ren << NVMC_CONFIG_WEN_Pos;
	nvmc_wait();

	NVIC_SystemReset();
	return 0;
}

SYS_INIT(cca_pcb_regout0_init, PRE_KERNEL_1, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT);
