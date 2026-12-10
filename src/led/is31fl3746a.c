/*
 * Lumissil IS31FL3746A LED driver with its 18 CSy outputs used as plain
 * current sinks: one LED per output, SW1-SW4 unconnected. LED n of the LED API
 * is output CS(n + 1), and its brightness is the output's PWM duty.
 *
 * The chip draws 2.3 mA while it runs, even with every LED dark, so it is kept
 * in software shutdown unless an LED is lit.
 *
 * Zephyr has no driver for this chip.
 */

#define DT_DRV_COMPAT issi_is31fl3746a

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/led.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(is31fl3746a, CONFIG_LED_LOG_LEVEL);

#define OUTPUT_COUNT 18
/*
 * Each output has a PWM and a scaling register for each of SW1-SW4. The
 * datasheet does not say which of them an output follows when nothing is
 * scanned, so all four are given the same value.
 */
#define SWITCH_COUNT 4

/* Registers reachable whichever page is selected. */
#define REG_ID 0xfc
#define REG_PAGE 0xfd
#define REG_PAGE_UNLOCK 0xfe
#define PAGE_UNLOCK_KEY 0xc5

/* Page 0: each output's PWM duty, in 256ths. */
#define PAGE_PWM 0
/* Page 1: each output's current scaling, and the function registers. */
#define PAGE_FUNCTION 1
#define PAGE_UNKNOWN 0xff

/* On both pages: CS1-CS18 on SW1, then on SW2, SW3 and SW4. */
#define REG_OUTPUT(sw, output) (0x01 + (sw) * OUTPUT_COUNT + (output))

#define REG_CONFIG 0x50
/* SWS = 0011: every CSy is a current sink and nothing is scanned. */
#define CONFIG_SINKS_ONLY (0x3 << 4)
/* SSD. While it is clear the chip is in software shutdown. */
#define CONFIG_RUN BIT(0)
#define REG_GLOBAL_CURRENT 0x51
#define REG_PULL_RESISTORS 0x52
#define REG_RESET 0x8f
#define RESET_KEY 0xae

/* The ID register reads as the bus address with 101 for its top three bits. */
#define CHIP_ID(addr) (0xa0 | (((addr) & 0x0f) << 1))

/*
 * An output sinks 343 V / RISET x GCC / 256 x SL / 256, where GCC is the
 * global current register and SL the output's scaling register. GCC stays at
 * its maximum and SL sets each LED's current.
 */
#define GLOBAL_CURRENT 0xff
#define SCALING_DIVISOR (343000000ULL * GLOBAL_CURRENT)
#define SCALING(node, prop, idx)                                                                   \
	(((uint64_t)DT_PROP_BY_IDX(node, prop, idx) * DT_PROP(node, riset_ohms) * 65536ULL +       \
	  SCALING_DIVISOR / 2) /                                                                   \
	 SCALING_DIVISOR)

struct is31fl3746a_config {
	struct i2c_dt_spec bus;
	/* 0: no LED on the output. */
	uint8_t scaling[OUTPUT_COUNT];
};

struct is31fl3746a_data {
	struct k_mutex lock;
	uint8_t pwm[OUTPUT_COUNT];
	/* The page the chip has selected. */
	uint8_t page;
	bool running;
};

static int is31fl3746a_select_page(const struct device *dev, uint8_t page)
{
	const struct is31fl3746a_config *config = dev->config;
	struct is31fl3746a_data *data = dev->data;
	int err;

	if (data->page == page) {
		return 0;
	}
	data->page = PAGE_UNKNOWN;
	/* Each unlock allows one write of the page register. */
	err = i2c_reg_write_byte_dt(&config->bus, REG_PAGE_UNLOCK, PAGE_UNLOCK_KEY);
	if (err < 0) {
		return err;
	}
	err = i2c_reg_write_byte_dt(&config->bus, REG_PAGE, page);
	if (err < 0) {
		return err;
	}
	data->page = page;
	return 0;
}

static int is31fl3746a_write(const struct device *dev, uint8_t page, uint8_t reg, uint8_t value)
{
	const struct is31fl3746a_config *config = dev->config;
	const int err = is31fl3746a_select_page(dev, page);

	return err < 0 ? err : i2c_reg_write_byte_dt(&config->bus, reg, value);
}

/* Run while any LED is lit. Called with the lock held. */
static int is31fl3746a_update_running(const struct device *dev)
{
	struct is31fl3746a_data *data = dev->data;
	bool run = false;
	int err;

	for (size_t i = 0; i < OUTPUT_COUNT; i++) {
		run = run || data->pwm[i] > 0;
	}
	if (run == data->running) {
		return 0;
	}
	err = is31fl3746a_write(dev, PAGE_FUNCTION, REG_CONFIG,
				CONFIG_SINKS_ONLY | (run ? CONFIG_RUN : 0));
	if (err < 0) {
		return err;
	}
	data->running = run;
	return 0;
}

static int is31fl3746a_set_brightness(const struct device *dev, uint32_t led, uint8_t value)
{
	const struct is31fl3746a_config *config = dev->config;
	struct is31fl3746a_data *data = dev->data;
	const uint8_t pwm = (uint32_t)value * UINT8_MAX / 100U;
	int err = 0;

	if (led >= OUTPUT_COUNT || config->scaling[led] == 0 || value > 100) {
		return -EINVAL;
	}

	k_mutex_lock(&data->lock, K_FOREVER);
	for (size_t sw = 0; sw < SWITCH_COUNT && err == 0; sw++) {
		err = is31fl3746a_write(dev, PAGE_PWM, REG_OUTPUT(sw, led), pwm);
	}
	if (err == 0) {
		data->pwm[led] = pwm;
		err = is31fl3746a_update_running(dev);
	}
	k_mutex_unlock(&data->lock);
	return err;
}

static int is31fl3746a_on(const struct device *dev, uint32_t led)
{
	return is31fl3746a_set_brightness(dev, led, 100);
}

static int is31fl3746a_off(const struct device *dev, uint32_t led)
{
	return is31fl3746a_set_brightness(dev, led, 0);
}

static const struct led_driver_api is31fl3746a_api = {
	.on = is31fl3746a_on,
	.off = is31fl3746a_off,
	.set_brightness = is31fl3746a_set_brightness,
};

static int is31fl3746a_configure(const struct device *dev)
{
	const struct is31fl3746a_config *config = dev->config;
	struct is31fl3746a_data *data = dev->data;
	uint8_t scaling[1 + SWITCH_COUNT * OUTPUT_COUNT];
	int err;

	/* Back to the power-on state: every output off, in software shutdown. */
	data->page = PAGE_UNKNOWN;
	err = is31fl3746a_write(dev, PAGE_FUNCTION, REG_RESET, RESET_KEY);
	if (err < 0) {
		return err;
	}
	k_msleep(1);
	data->page = PAGE_UNKNOWN;
	data->running = false;
	memset(data->pwm, 0, sizeof(data->pwm));

	err = is31fl3746a_select_page(dev, PAGE_FUNCTION);
	if (err < 0) {
		return err;
	}
	/* The register address advances by itself. */
	scaling[0] = REG_OUTPUT(0, 0);
	for (size_t sw = 0; sw < SWITCH_COUNT; sw++) {
		memcpy(&scaling[1 + sw * OUTPUT_COUNT], config->scaling, OUTPUT_COUNT);
	}
	err = i2c_write_dt(&config->bus, scaling, sizeof(scaling));
	if (err < 0) {
		return err;
	}
	err = is31fl3746a_write(dev, PAGE_FUNCTION, REG_GLOBAL_CURRENT, GLOBAL_CURRENT);
	if (err < 0) {
		return err;
	}
	/*
	 * No de-ghosting resistors: nothing is scanned, and they add to the
	 * current in hardware shutdown.
	 */
	err = is31fl3746a_write(dev, PAGE_FUNCTION, REG_PULL_RESISTORS, 0);
	if (err < 0) {
		return err;
	}
	return is31fl3746a_write(dev, PAGE_FUNCTION, REG_CONFIG, CONFIG_SINKS_ONLY);
}

static int is31fl3746a_init(const struct device *dev)
{
	const struct is31fl3746a_config *config = dev->config;
	struct is31fl3746a_data *data = dev->data;
	uint8_t id;
	int err;

	k_mutex_init(&data->lock);
	if (!i2c_is_ready_dt(&config->bus)) {
		LOG_ERR("%s: the I2C bus is not ready", dev->name);
		return -ENODEV;
	}
	err = i2c_reg_read_byte_dt(&config->bus, REG_ID, &id);
	if (err < 0) {
		LOG_ERR("%s: no answer (%d)", dev->name, err);
		return err;
	}
	if (id != CHIP_ID(config->bus.addr)) {
		LOG_WRN("%s: unexpected ID 0x%02x", dev->name, id);
	}
	err = is31fl3746a_configure(dev);
	if (err < 0) {
		LOG_ERR("%s: configuring failed (%d)", dev->name, err);
	}
	return err;
}

#define IS31FL3746A_CHECK_CURRENT(node, prop, idx)                                                 \
	BUILD_ASSERT(SCALING(node, prop, idx) <= UINT8_MAX,                                        \
		     "An LED current is more than riset-ohms allows");

#define IS31FL3746A_SCALING(node, prop, idx) SCALING(node, prop, idx),

#define IS31FL3746A_DEFINE(inst)                                                                   \
	BUILD_ASSERT(DT_INST_PROP_LEN(inst, led_currents_microamp) == OUTPUT_COUNT,                \
		     "led-currents-microamp needs an entry for each of CS1-CS18");                 \
	DT_INST_FOREACH_PROP_ELEM(inst, led_currents_microamp, IS31FL3746A_CHECK_CURRENT)          \
	static const struct is31fl3746a_config is31fl3746a_config_##inst = {                       \
		.bus = I2C_DT_SPEC_INST_GET(inst),                                                 \
		.scaling = {DT_INST_FOREACH_PROP_ELEM(inst, led_currents_microamp,                 \
						      IS31FL3746A_SCALING)},                       \
	};                                                                                         \
	static struct is31fl3746a_data is31fl3746a_data_##inst;                                    \
	DEVICE_DT_INST_DEFINE(inst, is31fl3746a_init, NULL, &is31fl3746a_data_##inst,              \
			      &is31fl3746a_config_##inst, POST_KERNEL, CONFIG_LED_INIT_PRIORITY,   \
			      &is31fl3746a_api);

DT_INST_FOREACH_STATUS_OKAY(IS31FL3746A_DEFINE)
