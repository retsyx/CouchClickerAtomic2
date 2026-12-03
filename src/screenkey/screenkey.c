/*
 * ScreenKey displays. ScreenKey i shows the image stored in slot i, or the
 * default smiley while the slot is empty.
 *
 * Temporary, for testing the switches: each press of a ScreenKey (its key
 * position) toggles a sad face in place of its image or smiley. Changing the
 * slot's image clears the sad face.
 *
 * Redraw requests only flag a key; a low-priority thread reads the image (or
 * renders the face) and sends it, so callers are never blocked by SPI. The
 * same thread darkens the displays while ZMK is idle and lights them again on
 * activity.
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/led.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <zmk/activity.h>
#include <zmk/event_manager.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/events/position_state_changed.h>

#include "face.h"
#include "screenkey.h"

#if IS_ENABLED(CONFIG_CCA_SCREENKEY_IMAGES)
#include "image_store.h"
#endif

LOG_MODULE_REGISTER(cca_screenkey, CONFIG_CCA_SCREENKEY_LOG_LEVEL);

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(cca_screenkeys) == 1,
	     "Exactly one cca,screenkeys node is supported");
BUILD_ASSERT(SCREENKEY_COUNT > 0, "No ScreenKeys defined");
BUILD_ASSERT(SCREENKEY_COUNT <= ATOMIC_BITS, "Too many ScreenKeys");
BUILD_ASSERT(FACE_WIDTH == SCREENKEY_WIDTH && FACE_HEIGHT == SCREENKEY_HEIGHT,
	     "The default face must fill a ScreenKey");

/* Images are drawn in horizontal strips to keep the DMA buffer small. */
#define STRIP_ROWS 16
#define STRIP_BYTES (SCREENKEY_WIDTH * STRIP_ROWS * FACE_BYTES_PER_PIXEL)
BUILD_ASSERT(SCREENKEY_HEIGHT % STRIP_ROWS == 0, "Strips must tile the display");

#define SCREENKEY_DISPLAY_NODE(node) DT_PHANDLE(node, display)
#define SCREENKEY_DISPLAY(node) DEVICE_DT_GET(SCREENKEY_DISPLAY_NODE(node)),

static const struct device *const displays[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(SCREENKEYS_NODE, SCREENKEY_DISPLAY)};

#define SCREENKEY_POSITION(node) DT_PROP(node, key_position),

static const uint32_t key_positions[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(SCREENKEYS_NODE, SCREENKEY_POSITION)};

/* Bit i: ScreenKey i shows the sad face. */
static atomic_t sad_faces;
/* Bit i: ScreenKey i needs redrawing. */
static atomic_t dirty;
/* Wakes the thread: a key needs redrawing, or ZMK's activity state changed. */
static K_SEM_DEFINE(update_sem, 0, 1);
/*
 * Held while drawing or changing the displays' power. Once powered_off is set,
 * the displays are left alone.
 */
static K_MUTEX_DEFINE(draw_lock);
static bool powered_off;

/* Static RAM is required by EasyDMA, which also cannot read flash. */
static uint8_t strip[STRIP_BYTES] __aligned(4);

#if DT_NODE_HAS_PROP(SCREENKEYS_NODE, reset_gpios)
BUILD_ASSERT(CONFIG_CCA_SCREENKEY_RESET_INIT_PRIORITY < CONFIG_DISPLAY_INIT_PRIORITY,
	     "The shared reset must run before the display drivers initialize");

/*
 * Pulse the shared reset line once, before any display driver runs. Display
 * drivers that each pulsed it would wipe panels initialized before them.
 */
static int screenkey_reset_displays(void)
{
	const struct gpio_dt_spec reset = GPIO_DT_SPEC_GET(SCREENKEYS_NODE, reset_gpios);
	int err;

	if (!gpio_is_ready_dt(&reset)) {
		return -ENODEV;
	}
	err = gpio_pin_configure_dt(&reset, GPIO_OUTPUT_ACTIVE);
	if (err < 0) {
		return err;
	}
	k_sleep(K_MSEC(1));
	err = gpio_pin_set_dt(&reset, 0);
	if (err < 0) {
		return err;
	}
	/* The ST7735 accepts commands 120 ms after reset is released. */
	k_sleep(K_MSEC(120));
	return 0;
}

SYS_INIT(screenkey_reset_displays, POST_KERNEL, CONFIG_CCA_SCREENKEY_RESET_INIT_PRIORITY);
#endif

#if DT_NODE_HAS_PROP(SCREENKEYS_NODE, pwms)
static const struct pwm_dt_spec backlight = PWM_DT_SPEC_GET(SCREENKEYS_NODE);

static int backlight_init(void)
{
	return pwm_is_ready_dt(&backlight) ? 0 : -ENODEV;
}

static int backlight_set(uint32_t percent)
{
	return pwm_set_pulse_dt(&backlight, backlight.period * percent / 100U);
}
#elif DT_NODE_HAS_PROP(SCREENKEYS_NODE, backlight_controller)
#define SCREENKEY_BACKLIGHT_CHECK(node)                                                            \
	BUILD_ASSERT(DT_NODE_HAS_PROP(node, backlight_channel),                                    \
		     "Each ScreenKey needs a backlight-channel");
DT_FOREACH_CHILD_STATUS_OKAY(SCREENKEYS_NODE, SCREENKEY_BACKLIGHT_CHECK)

#define SCREENKEY_BACKLIGHT_CHANNEL(node) DT_PROP(node, backlight_channel),

static const struct device *const backlight =
	DEVICE_DT_GET(DT_PHANDLE(SCREENKEYS_NODE, backlight_controller));
static const uint32_t backlight_channels[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(SCREENKEYS_NODE, SCREENKEY_BACKLIGHT_CHANNEL)};

#if DT_NODE_HAS_PROP(SCREENKEYS_NODE, backlight_max_current_microamp)
/*
 * Temporary. Zephyr 3.5's LP5562 driver leaves the outputs at the chip's
 * power-on current, 17.5 mA. Newer Zephyr sets it from *-output-current
 * properties on the LP5562's own devicetree node. When ZMK moves to one, set
 * those instead and delete this, with backlight-max-current-microamp.
 */
#define BACKLIGHT_NODE DT_PHANDLE(SCREENKEYS_NODE, backlight_controller)
#define LP5562_CURRENT_STEP_MICROAMP 100
#define LP5562_CURRENT                                                                             \
	(DT_PROP(SCREENKEYS_NODE, backlight_max_current_microamp) / LP5562_CURRENT_STEP_MICROAMP)

BUILD_ASSERT(DT_NODE_HAS_COMPAT(BACKLIGHT_NODE, ti_lp5562),
	     "backlight-max-current-microamp needs a ti,lp5562 backlight-controller");
BUILD_ASSERT(LP5562_CURRENT <= UINT8_MAX, "An LP5562 output sinks at most 25.5 mA");

/* Current registers of the B, G, R and W outputs, in LED channel order. */
static const uint8_t lp5562_current_regs[] = {0x05, 0x06, 0x07, 0x0f};

static int backlight_set_max_current(void)
{
	const struct i2c_dt_spec bus = I2C_DT_SPEC_GET(BACKLIGHT_NODE);

	for (size_t i = 0; i < ARRAY_SIZE(backlight_channels); i++) {
		int err;

		if (backlight_channels[i] >= ARRAY_SIZE(lp5562_current_regs)) {
			return -EINVAL;
		}
		err = i2c_reg_write_byte_dt(&bus, lp5562_current_regs[backlight_channels[i]],
					    LP5562_CURRENT);
		if (err < 0) {
			return err;
		}
	}
	return 0;
}
#else
static int backlight_set_max_current(void)
{
	return 0;
}
#endif

static int backlight_init(void)
{
	return device_is_ready(backlight) ? backlight_set_max_current() : -ENODEV;
}

static int backlight_set(uint32_t percent)
{
	int ret = 0;

	for (size_t i = 0; i < ARRAY_SIZE(backlight_channels); i++) {
		const int err = led_set_brightness(backlight, backlight_channels[i], percent);

		if (err < 0) {
			ret = err;
		}
	}
	return ret;
}
#else
static int backlight_init(void)
{
	return 0;
}

static int backlight_set(uint32_t percent)
{
	ARG_UNUSED(percent);
	return 0;
}
#endif

static bool has_image(size_t key)
{
#if IS_ENABLED(CONFIG_CCA_SCREENKEY_IMAGES)
	return image_store_get(key, NULL, NULL);
#else
	ARG_UNUSED(key);
	return false;
#endif
}

static int fill_strip(size_t key, bool image, bool happy, int y)
{
#if IS_ENABLED(CONFIG_CCA_SCREENKEY_IMAGES)
	if (image) {
		return image_store_read(key, (size_t)y * SCREENKEY_WIDTH * FACE_BYTES_PER_PIXEL,
					strip, sizeof(strip));
	}
#endif
	face_render_rows(strip, happy, y, STRIP_ROWS);
	return 0;
}

static int screenkey_check_display(const struct device *display)
{
	struct display_capabilities caps;

	if (!device_is_ready(display)) {
		LOG_ERR("Display %s is not ready", display->name);
		return -ENODEV;
	}
	display_get_capabilities(display, &caps);
	if (caps.x_resolution != SCREENKEY_WIDTH || caps.y_resolution != SCREENKEY_HEIGHT ||
	    caps.current_pixel_format != PIXEL_FORMAT_RGB_565) {
		LOG_ERR("Display %s is not a %dx%d RGB565 panel", display->name, SCREENKEY_WIDTH,
			SCREENKEY_HEIGHT);
		return -ENOTSUP;
	}
	return 0;
}

static int screenkey_draw(size_t key)
{
	const struct display_buffer_descriptor desc = {
		.buf_size = sizeof(strip),
		.width = SCREENKEY_WIDTH,
		.height = STRIP_ROWS,
		.pitch = SCREENKEY_WIDTH,
	};
	const bool sad = atomic_test_bit(&sad_faces, key);
	const bool image = !sad && has_image(key);

	for (int y = 0; y < SCREENKEY_HEIGHT; y += STRIP_ROWS) {
		int err = fill_strip(key, image, !sad, y);

		if (err < 0) {
			return err;
		}
		err = display_write(displays[key], 0, y, &desc, strip);
		if (err < 0) {
			return err;
		}
	}
	return 0;
}

/* Called with draw_lock held. */
static void screenkey_redraw_dirty(atomic_val_t usable)
{
	const atomic_val_t pending = atomic_clear(&dirty) & usable;

	for (size_t i = 0; i < SCREENKEY_COUNT; i++) {
		if (!(pending & BIT(i))) {
			continue;
		}
		const int err = screenkey_draw(i);

		if (err < 0) {
			LOG_ERR("Drawing ScreenKey %zu failed (%d)", i, err);
		}
	}
}

/*
 * Panel sleep. The display driver's power management sends the same commands,
 * but waits out the settling time for one panel after another, and needs
 * CONFIG_PM_DEVICE. Sending them here lets all the panels settle at once. The
 * driver releases the bus after every call, so this does not disturb it, and
 * its suspend at deep sleep repeats SLPIN, which a sleeping panel ignores. A
 * sleeping panel keeps its memory and can still be drawn.
 */
#define ST7735_CMD_SLPIN 0x10
#define ST7735_CMD_SLPOUT 0x11
/* After SLPIN or SLPOUT the ST7735 takes no command for 120 ms. */
#define ST7735_SLEEP_SETTLE_TIME K_MSEC(120)

#define SCREENKEY_SPI(node)                                                                        \
	SPI_DT_SPEC_GET(SCREENKEY_DISPLAY_NODE(node), SPI_OP_MODE_MASTER | SPI_WORD_SET(8), 0),
#define SCREENKEY_DC(node) GPIO_DT_SPEC_GET(SCREENKEY_DISPLAY_NODE(node), cmd_data_gpios),

static const struct spi_dt_spec display_spis[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(SCREENKEYS_NODE, SCREENKEY_SPI)};
static const struct gpio_dt_spec display_dcs[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(SCREENKEYS_NODE, SCREENKEY_DC)};

static int screenkey_send_command(size_t key, uint8_t cmd)
{
	const struct spi_buf buf = {.buf = &cmd, .len = sizeof(cmd)};
	const struct spi_buf_set bufs = {.buffers = &buf, .count = 1};
	/* Active selects a command, as in the display driver. */
	const int err = gpio_pin_set_dt(&display_dcs[key], 1);

	return err < 0 ? err : spi_write_dt(&display_spis[key], &bufs);
}

static void screenkey_sleep_panels(atomic_val_t usable, bool sleep)
{
	for (size_t i = 0; i < SCREENKEY_COUNT; i++) {
		if (!(usable & BIT(i))) {
			continue;
		}
		const int err =
			screenkey_send_command(i, sleep ? ST7735_CMD_SLPIN : ST7735_CMD_SLPOUT);

		if (err < 0) {
			LOG_ERR("%s ScreenKey %zu failed (%d)", sleep ? "Sleeping" : "Waking", i, err);
		}
	}
	k_sleep(ST7735_SLEEP_SETTLE_TIME);
}

/*
 * Follow ZMK's activity state: lit while active, dimmed while idle, and at 0 %
 * with the panels asleep. The backlights go dark before the panels sleep and
 * light only once they have woken. Called with draw_lock held. Returns whether
 * the displays are now idle.
 */
static bool screenkey_follow_activity(atomic_val_t usable, bool idle)
{
	const bool sleep = CONFIG_CCA_SCREENKEY_IDLE_BACKLIGHT_PERCENT == 0;
	const bool now_idle = zmk_activity_get_state() != ZMK_ACTIVITY_ACTIVE;

	if (now_idle == idle) {
		return idle;
	}
	if (now_idle) {
		if (backlight_set(CONFIG_CCA_SCREENKEY_IDLE_BACKLIGHT_PERCENT) < 0) {
			LOG_ERR("Dimming the backlight failed");
		}
		if (sleep) {
			screenkey_sleep_panels(usable, true);
		}
	} else {
		if (sleep) {
			screenkey_sleep_panels(usable, false);
		}
		if (backlight_set(CONFIG_CCA_SCREENKEY_BACKLIGHT_PERCENT) < 0) {
			LOG_ERR("Setting the backlight failed");
		}
	}
	return now_idle;
}

void screenkey_redraw(size_t key)
{
	if (key < SCREENKEY_COUNT) {
		/* Show the slot's new contents, not the sad face. */
		atomic_clear_bit(&sad_faces, key);
		atomic_or(&dirty, BIT(key));
		k_sem_give(&update_sem);
	}
}

static void screenkey_thread(void)
{
	atomic_val_t usable = 0;
	bool idle = false;

	if (backlight_init() < 0 || backlight_set(0) < 0) {
		LOG_ERR("The backlight is not ready");
	}
	for (size_t i = 0; i < SCREENKEY_COUNT; i++) {
		if (screenkey_check_display(displays[i]) == 0) {
			usable |= BIT(i);
		}
	}

	/* Draw every key before turning the displays and backlight on. */
	atomic_or(&dirty, usable);
	k_mutex_lock(&draw_lock, K_FOREVER);
	screenkey_redraw_dirty(usable);
	k_mutex_unlock(&draw_lock);
	for (size_t i = 0; i < SCREENKEY_COUNT; i++) {
		if ((usable & BIT(i)) && display_blanking_off(displays[i]) < 0) {
			LOG_ERR("Turning on ScreenKey %zu failed", i);
		}
	}
	if (backlight_set(CONFIG_CCA_SCREENKEY_BACKLIGHT_PERCENT) < 0) {
		LOG_ERR("Setting the backlight failed");
	}

	while (true) {
		k_sem_take(&update_sem, K_FOREVER);
		k_mutex_lock(&draw_lock, K_FOREVER);
		if (!powered_off) {
			/*
			 * Draw first, even into sleeping panels, so that a key
			 * press that wakes the displays shows its result as
			 * soon as they light.
			 */
			screenkey_redraw_dirty(usable);
			idle = screenkey_follow_activity(usable, idle);
		}
		k_mutex_unlock(&draw_lock);
	}
}

K_THREAD_DEFINE(cca_screenkey_thread, CONFIG_CCA_SCREENKEY_THREAD_STACK_SIZE, screenkey_thread,
		NULL, NULL, NULL, CONFIG_CCA_SCREENKEY_THREAD_PRIORITY, 0, 0);

static int screenkey_position_listener(const zmk_event_t *eh)
{
	const struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);

	if (ev == NULL || !ev->state) {
		return ZMK_EV_EVENT_BUBBLE;
	}
	for (size_t i = 0; i < SCREENKEY_COUNT; i++) {
		if (key_positions[i] == ev->position) {
			atomic_xor(&sad_faces, BIT(i));
			atomic_or(&dirty, BIT(i));
			k_sem_give(&update_sem);
		}
	}
	return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(cca_screenkey, screenkey_position_listener);
ZMK_SUBSCRIPTION(cca_screenkey, zmk_position_state_changed);

#if DT_NODE_HAS_PROP(SCREENKEYS_NODE, vdd_supply)
#define SCREENKEY_BUS(node) DEVICE_DT_GET(DT_BUS(SCREENKEY_DISPLAY_NODE(node))),
#define SCREENKEY_CS(node) SPI_CS_GPIOS_DT_SPEC_GET(SCREENKEY_DISPLAY_NODE(node)),

static const struct device *const vdd = DEVICE_DT_GET(DT_PHANDLE(SCREENKEYS_NODE, vdd_supply));

static const struct device *const buses[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(SCREENKEYS_NODE, SCREENKEY_BUS)};

/* Every GPIO that drives a display input. */
static const struct gpio_dt_spec signal_gpios[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(SCREENKEYS_NODE, SCREENKEY_CS)
	DT_FOREACH_CHILD_STATUS_OKAY(SCREENKEYS_NODE, SCREENKEY_DC)
#if DT_NODE_HAS_PROP(SCREENKEYS_NODE, reset_gpios)
	GPIO_DT_SPEC_GET(SCREENKEYS_NODE, reset_gpios),
#endif
};

/*
 * Deep sleep keeps every GPIO as it is, so a supply left on stays on. Switch
 * the displays' supply off, first releasing every line into them: a panel's
 * inputs must not be driven while it is unpowered. Waking up is a reset, which
 * powers and initializes the displays again.
 */
static void screenkey_power_off(void)
{
	k_mutex_lock(&draw_lock, K_FOREVER);
	powered_off = true;
	k_mutex_unlock(&draw_lock);

	(void)backlight_set(0);
#if IS_ENABLED(CONFIG_PM_DEVICE)
	for (size_t i = 0; i < SCREENKEY_COUNT; i++) {
		(void)pm_device_action_run(displays[i], PM_DEVICE_ACTION_SUSPEND);
	}
	/* Puts the bus pins in their sleep state. */
	for (size_t i = 0; i < ARRAY_SIZE(buses); i++) {
		(void)pm_device_action_run(buses[i], PM_DEVICE_ACTION_SUSPEND);
	}
#endif
	for (size_t i = 0; i < ARRAY_SIZE(signal_gpios); i++) {
		(void)gpio_pin_configure_dt(&signal_gpios[i], GPIO_DISCONNECTED);
	}
	if (regulator_disable(vdd) < 0) {
		LOG_ERR("Switching the displays' supply off failed");
	}
}
#endif

static int screenkey_activity_listener(const zmk_event_t *eh)
{
	const struct zmk_activity_state_changed *ev = as_zmk_activity_state_changed(eh);

	if (ev == NULL) {
		return ZMK_EV_EVENT_BUBBLE;
	}
#if DT_NODE_HAS_PROP(SCREENKEYS_NODE, vdd_supply)
	/* The SoC powers off as soon as the listeners return. */
	if (ev->state == ZMK_ACTIVITY_SLEEP) {
		screenkey_power_off();
		return ZMK_EV_EVENT_BUBBLE;
	}
#endif
	/* Waking the panels takes too long for a listener: the thread does it. */
	k_sem_give(&update_sem);
	return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(cca_screenkey_power, screenkey_activity_listener);
ZMK_SUBSCRIPTION(cca_screenkey_power, zmk_activity_state_changed);
