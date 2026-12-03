/*
 * Motion sensing with a Bosch BMA400.
 *
 * The accelerometer stays in its low-power mode, comparing each sample with a
 * reference taken when it was armed, and raises INT1 when they differ. That
 * counts as activity for ZMK, like a key press, and INT1 also wakes the SoC
 * from deep sleep. After each event the sensor is left alone for a hold time
 * and then armed again. Arming takes a new reference, so a remote put down in
 * a new position stops reporting motion.
 *
 * The sensor settings and the hold-then-rearm sequence are those of the
 * nrf-matter-thread-ble-esd mailbox sensor. They are not tuned for a remote.
 *
 * Sensor access runs on its own work queue: arming takes tens of
 * milliseconds, which would stall key scanning on the system work queue.
 */

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <zmk/event_manager.h>
#include <zmk/events/sensor_event.h>
#include <zmk/sensors.h>

#include "bma400/bma400.h"

LOG_MODULE_REGISTER(cca_motion, CONFIG_CCA_MOTION_LOG_LEVEL);

#define SENSOR_NODE DT_INST(0, bosch_bma400)

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(bosch_bma400) == 1, "Exactly one bosch,bma400 node is supported");
/* Motion is reported as a sensor event, which a keymap with sensors would act on. */
BUILD_ASSERT(!ZMK_KEYMAP_HAS_SENSORS, "Motion sensing does not work with keymap sensors");

static const struct i2c_dt_spec bus = I2C_DT_SPEC_GET(SENSOR_NODE);
static const struct gpio_dt_spec int1 = GPIO_DT_SPEC_GET(SENSOR_NODE, int1_gpios);

static struct bma400_dev sensor;
static struct gpio_callback int1_callback;

static K_THREAD_STACK_DEFINE(motion_stack, CONFIG_CCA_MOTION_THREAD_STACK_SIZE);
static struct k_work_q motion_queue;

static void motion_work_handler(struct k_work *work);
static void arm_work_handler(struct k_work *work);
static void activity_work_handler(struct k_work *work);

static K_WORK_DEFINE(motion_work, motion_work_handler);
static K_WORK_DELAYABLE_DEFINE(arm_work, arm_work_handler);
static K_WORK_DEFINE(activity_work, activity_work_handler);

static BMA400_INTF_RET_TYPE sensor_read(uint8_t reg, uint8_t *data, uint32_t length, void *intf)
{
	ARG_UNUSED(intf);
	return i2c_write_read_dt(&bus, &reg, 1, data, length) == 0 ? BMA400_INTF_RET_SUCCESS
								    : BMA400_E_COM_FAIL;
}

static BMA400_INTF_RET_TYPE sensor_write(uint8_t reg, const uint8_t *data, uint32_t length,
					 void *intf)
{
	/* The register and its data must go in one transfer. Bosch's API writes a byte at a time. */
	uint8_t bytes[1 + 8];

	ARG_UNUSED(intf);
	if (length > sizeof(bytes) - 1) {
		return BMA400_E_COM_FAIL;
	}
	bytes[0] = reg;
	memcpy(&bytes[1], data, length);
	return i2c_write_dt(&bus, bytes, length + 1) == 0 ? BMA400_INTF_RET_SUCCESS
							  : BMA400_E_COM_FAIL;
}

static void sensor_delay_us(uint32_t period, void *intf)
{
	ARG_UNUSED(intf);
	if (period != 0) {
		k_usleep(period);
	}
}

/*
 * The wake-up detector runs in low-power mode: 25 Hz, +/-4 g, the reset
 * defaults. It drives INT1 without the sensor's own auto wake-up, which would
 * take it out of low-power mode.
 */
static int8_t sensor_configure_motion(void)
{
	struct bma400_device_conf wakeup = {
		.type = BMA400_AUTOWAKEUP_INT,
		.param.wakeup = {
			.wakeup_ref_update = BMA400_UPDATE_ONE_TIME,
			.sample_count = BMA400_SAMPLE_COUNT_8,
			.wakeup_axes_en = BMA400_AXIS_XYZ_EN,
			.int_wkup_threshold = 4,
			.int_wkup_ref_x = 255,
			.int_wkup_ref_y = 255,
			.int_wkup_ref_z = 255,
			.int_chan = BMA400_INT_CHANNEL_1,
		},
	};
	struct bma400_device_conf pin = {
		.type = BMA400_INT_PIN_CONF,
		.param.int_conf = {
			.int_chan = BMA400_INT_CHANNEL_1,
			.pin_conf = BMA400_INT_PUSH_PULL_ACTIVE_1,
		},
	};
	struct bma400_int_enable interrupts[] = {
		{.type = BMA400_LATCH_INT_EN, .conf = BMA400_DISABLE},
		{.type = BMA400_AUTO_WAKEUP_EN, .conf = BMA400_DISABLE},
	};
	/* Nothing reads the FIFO; disabling its read path saves 100 nA. */
	const uint8_t fifo_read_disable = 0x01;
	int8_t rslt;

	rslt = bma400_set_device_conf(&wakeup, 1, &sensor);
	if (rslt == BMA400_OK) {
		rslt = bma400_set_device_conf(&pin, 1, &sensor);
	}
	if (rslt == BMA400_OK) {
		rslt = bma400_enable_interrupt(interrupts, ARRAY_SIZE(interrupts), &sensor);
	}
	if (rslt == BMA400_OK) {
		rslt = bma400_set_regs(BMA400_REG_FIFO_READ_EN, &fifo_read_disable, 1, &sensor);
	}
	if (rslt == BMA400_OK) {
		rslt = bma400_set_power_mode(BMA400_MODE_LOW_POWER, &sensor);
	}
	return rslt;
}

static int8_t sensor_setup(void)
{
	int8_t rslt;

	sensor = (struct bma400_dev){
		.intf = BMA400_I2C_INTF,
		.intf_ptr = (void *)&bus,
		.read = sensor_read,
		.write = sensor_write,
		.delay_us = sensor_delay_us,
	};
	rslt = bma400_soft_reset(&sensor);
	if (rslt == BMA400_OK) {
		rslt = bma400_init(&sensor);
	}
	if (rslt == BMA400_OK) {
		rslt = bma400_set_power_mode(BMA400_MODE_NORMAL, &sensor);
	}
	if (rslt == BMA400_OK) {
		rslt = sensor_configure_motion();
	}
	return rslt;
}

static void activity_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	/* ZMK's activity tracking treats any sensor event as activity. */
	raise_zmk_sensor_event((struct zmk_sensor_event){.timestamp = k_uptime_get()});
}

/* Set the sensor up from scratch, which takes a new reference, and enable INT1. */
static void arm_work_handler(struct k_work *work)
{
	uint16_t status;
	int8_t rslt;
	int err;

	ARG_UNUSED(work);
	gpio_pin_interrupt_configure_dt(&int1, GPIO_INT_DISABLE);

	rslt = sensor_setup();
	if (rslt == BMA400_OK) {
		rslt = bma400_get_interrupt_status(&status, &sensor);
	}
	if (rslt != BMA400_OK) {
		LOG_WRN("BMA400 not available (%d), trying again in %d s", rslt,
			CONFIG_CCA_MOTION_RETRY_MS / 1000);
		gpio_pin_configure_dt(&int1, GPIO_INPUT | GPIO_PULL_DOWN);
		k_work_reschedule_for_queue(&motion_queue, &arm_work,
					    K_MSEC(CONFIG_CCA_MOTION_RETRY_MS));
		return;
	}

	err = gpio_pin_configure_dt(&int1, GPIO_INPUT);
	if (err == 0) {
		err = gpio_pin_interrupt_configure_dt(&int1, GPIO_INT_EDGE_TO_ACTIVE);
	}
	if (err < 0) {
		LOG_ERR("Enabling the motion interrupt failed (%d)", err);
		return;
	}
	/* INT1 may have risen before its interrupt was enabled. */
	if (gpio_pin_get_dt(&int1) > 0) {
		gpio_pin_interrupt_configure_dt(&int1, GPIO_INT_DISABLE);
		k_work_submit_to_queue(&motion_queue, &motion_work);
	}
}

/* INT1 rose, and its interrupt is disabled until the sensor is armed again. */
static void motion_work_handler(struct k_work *work)
{
	uint16_t status = 0;

	ARG_UNUSED(work);
	if (bma400_get_interrupt_status(&status, &sensor) != BMA400_OK) {
		k_work_reschedule_for_queue(&motion_queue, &arm_work, K_NO_WAIT);
		return;
	}
	LOG_DBG("Motion, interrupt status 0x%04x", status);
	k_work_submit(&activity_work);
	k_work_reschedule_for_queue(&motion_queue, &arm_work, K_MSEC(CONFIG_CCA_MOTION_HOLD_MS));
}

static void int1_handler(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	gpio_pin_interrupt_configure_dt(&int1, GPIO_INT_DISABLE);
	k_work_submit_to_queue(&motion_queue, &motion_work);
}

static int motion_init(void)
{
	int err;

	if (!i2c_is_ready_dt(&bus) || !gpio_is_ready_dt(&int1)) {
		LOG_ERR("The BMA400's bus or interrupt pin is not ready");
		return -ENODEV;
	}
	err = gpio_pin_configure_dt(&int1, GPIO_INPUT | GPIO_PULL_DOWN);
	if (err < 0) {
		return err;
	}
	gpio_init_callback(&int1_callback, int1_handler, BIT(int1.pin));
	err = gpio_add_callback(int1.port, &int1_callback);
	if (err < 0) {
		return err;
	}

	k_work_queue_start(&motion_queue, motion_stack, K_THREAD_STACK_SIZEOF(motion_stack),
			   CONFIG_CCA_MOTION_THREAD_PRIORITY, NULL);
	k_thread_name_set(&motion_queue.thread, "cca_motion");
	k_work_schedule_for_queue(&motion_queue, &arm_work, K_NO_WAIT);
	return 0;
}

SYS_INIT(motion_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
