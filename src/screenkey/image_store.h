#ifndef CCA_SCREENKEY_IMAGE_STORE_H
#define CCA_SCREENKEY_IMAGE_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "screenkey.h"

/* 128x128 RGB565, most-significant byte first, rows top to bottom. */
#define IMAGE_FORMAT_RGB565 0
#define IMAGE_SIZE (SCREENKEY_WIDTH * SCREENKEY_HEIGHT * 2)

/*
 * One slot per ScreenKey. A slot holds an image once image_store_commit()
 * succeeds, and until it is erased or cleared.
 */

/* True if the key's slot holds an image. length and crc may be NULL. */
bool image_store_get(size_t key, uint32_t *length, uint32_t *crc);

/* Read image bytes [offset, offset + len) of the key's slot. */
int image_store_read(size_t key, size_t offset, void *buf, size_t len);

/* Erase the whole slot, ready for image_store_write(). */
int image_store_erase(size_t key);

/* Program image bytes. offset and len must be multiples of 4. */
int image_store_write(size_t key, size_t offset, const void *buf, size_t len);

/*
 * Check the written image against crc (CRC-32/IEEE) and mark the slot valid.
 * Returns -EBADMSG on a CRC mismatch.
 */
int image_store_commit(size_t key, uint32_t length, uint32_t crc);

/* Mark the slot empty. */
int image_store_clear(size_t key);

#endif
