/*
 * ScreenKey image slots in a flash partition.
 *
 * Slot i starts at i * SLOT_SIZE. Its first erase sector holds the header,
 * which is written last (after the image is verified) and erased first, so a
 * slot is valid exactly when its header is.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include "image_store.h"

#define IMAGE_PARTITION_NODE DT_PHANDLE(SCREENKEYS_NODE, image_partition)

/* SPI NOR flash and the nRF52840's own flash both erase 4 KB sectors. */
#define SECTOR_SIZE 0x1000
#define HEADER_SIZE SECTOR_SIZE
#define SLOT_SIZE (HEADER_SIZE + ROUND_UP(IMAGE_SIZE, SECTOR_SIZE))

BUILD_ASSERT(DT_REG_SIZE(IMAGE_PARTITION_NODE) >= SCREENKEY_COUNT * SLOT_SIZE,
	     "The image partition is too small for one image per ScreenKey");

#define HEADER_MAGIC 0x494b5343 /* "CSKI" */

struct image_header {
	uint32_t magic;
	uint8_t format;
	uint8_t reserved[3];
	uint32_t length;
	uint32_t crc;
};

static const struct flash_area *area;

static int image_store_init(void)
{
	return flash_area_open(DT_FIXED_PARTITION_ID(IMAGE_PARTITION_NODE), &area);
}

SYS_INIT(image_store_init, APPLICATION, 0);

static off_t slot_offset(size_t key)
{
	return (off_t)key * SLOT_SIZE;
}

bool image_store_get(size_t key, uint32_t *length, uint32_t *crc)
{
	struct image_header header;

	if (area == NULL || key >= SCREENKEY_COUNT ||
	    flash_area_read(area, slot_offset(key), &header, sizeof(header)) < 0) {
		return false;
	}
	if (header.magic != HEADER_MAGIC || header.format != IMAGE_FORMAT_RGB565 ||
	    header.length != IMAGE_SIZE) {
		return false;
	}
	if (length != NULL) {
		*length = header.length;
	}
	if (crc != NULL) {
		*crc = header.crc;
	}
	return true;
}

int image_store_read(size_t key, size_t offset, void *buf, size_t len)
{
	if (area == NULL) {
		return -ENODEV;
	}
	if (key >= SCREENKEY_COUNT || offset + len > IMAGE_SIZE) {
		return -EINVAL;
	}
	return flash_area_read(area, slot_offset(key) + HEADER_SIZE + offset, buf, len);
}

int image_store_erase(size_t key)
{
	if (area == NULL) {
		return -ENODEV;
	}
	if (key >= SCREENKEY_COUNT) {
		return -EINVAL;
	}
	/* The header sector goes first, so the slot is invalid from the start. */
	return flash_area_erase(area, slot_offset(key), SLOT_SIZE);
}

int image_store_write(size_t key, size_t offset, const void *buf, size_t len)
{
	if (area == NULL) {
		return -ENODEV;
	}
	if (key >= SCREENKEY_COUNT || offset + len > IMAGE_SIZE || offset % 4 || len % 4) {
		return -EINVAL;
	}
	return flash_area_write(area, slot_offset(key) + HEADER_SIZE + offset, buf, len);
}

int image_store_commit(size_t key, uint32_t length, uint32_t crc)
{
	uint8_t buf[256] __aligned(4);
	uint32_t actual = 0;
	int err;

	if (area == NULL) {
		return -ENODEV;
	}
	if (key >= SCREENKEY_COUNT || length != IMAGE_SIZE) {
		return -EINVAL;
	}
	for (size_t offset = 0; offset < length; offset += sizeof(buf)) {
		const size_t n = MIN(sizeof(buf), length - offset);

		err = image_store_read(key, offset, buf, n);
		if (err < 0) {
			return err;
		}
		actual = crc32_ieee_update(actual, buf, n);
	}
	if (actual != crc) {
		return -EBADMSG;
	}

	const struct image_header header = {
		.magic = HEADER_MAGIC,
		.format = IMAGE_FORMAT_RGB565,
		.length = length,
		.crc = crc,
	};

	return flash_area_write(area, slot_offset(key), &header, sizeof(header));
}

int image_store_clear(size_t key)
{
	if (area == NULL) {
		return -ENODEV;
	}
	if (key >= SCREENKEY_COUNT) {
		return -EINVAL;
	}
	return flash_area_erase(area, slot_offset(key), HEADER_SIZE);
}
