/*
 * ScreenKey displays. ScreenKey i shows the image stored in slot i, or the
 * default smiley while the slot is empty.
 *
 * Temporary, for testing the switches: each press of a ScreenKey (its key
 * position) toggles a sad face in place of its image or smiley. Changing the
 * slot's image clears the sad face.
 *
 * Redraw requests only flag a key; a low-priority thread reads the image (or
 * renders the face) and sends it, so callers are never blocked by SPI.
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <zmk/event_manager.h>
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

#define SCREENKEY_DISPLAY(node) DEVICE_DT_GET(DT_PHANDLE(node, display)),

static const struct device *const displays[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(SCREENKEYS_NODE, SCREENKEY_DISPLAY)};

#define SCREENKEY_POSITION(node) DT_PROP(node, key_position),

static const uint32_t key_positions[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(SCREENKEYS_NODE, SCREENKEY_POSITION)};

/* Bit i: ScreenKey i shows the sad face. */
static atomic_t sad_faces;
/* Bit i: ScreenKey i needs redrawing. */
static atomic_t dirty;
static K_SEM_DEFINE(redraw_sem, 0, 1);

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

void screenkey_redraw(size_t key)
{
	if (key < SCREENKEY_COUNT) {
		/* Show the slot's new contents, not the sad face. */
		atomic_clear_bit(&sad_faces, key);
		atomic_or(&dirty, BIT(key));
		k_sem_give(&redraw_sem);
	}
}

static void screenkey_thread(void)
{
	atomic_val_t usable = 0;

	if (backlight_init() < 0 || backlight_set(0) < 0) {
		LOG_ERR("Backlight PWM is not ready");
	}
	for (size_t i = 0; i < SCREENKEY_COUNT; i++) {
		if (screenkey_check_display(displays[i]) == 0) {
			usable |= BIT(i);
		}
	}

	/* Draw every key before turning the displays and backlight on. */
	atomic_or(&dirty, usable);
	screenkey_redraw_dirty(usable);
	for (size_t i = 0; i < SCREENKEY_COUNT; i++) {
		if ((usable & BIT(i)) && display_blanking_off(displays[i]) < 0) {
			LOG_ERR("Turning on ScreenKey %zu failed", i);
		}
	}
	if (backlight_set(CONFIG_CCA_SCREENKEY_BACKLIGHT_PERCENT) < 0) {
		LOG_ERR("Setting the backlight failed");
	}

	while (true) {
		k_sem_take(&redraw_sem, K_FOREVER);
		screenkey_redraw_dirty(usable);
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
			k_sem_give(&redraw_sem);
		}
	}
	return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(cca_screenkey, screenkey_position_listener);
ZMK_SUBSCRIPTION(cca_screenkey, zmk_position_state_changed);
