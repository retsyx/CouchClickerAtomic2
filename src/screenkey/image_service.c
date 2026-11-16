/*
 * ScreenKey image service: a GATT service through which a bonded host
 * uploads one image per ScreenKey. The protocol is described in
 * other/tools/README.md.
 *
 * Control requests are queued to a worker thread, which replies with
 * notifications, so slow flash work never blocks the Bluetooth stack. Image
 * data is programmed into flash as it arrives; when that falls behind, BLE
 * flow control slows the sender.
 */

#include <string.h>

#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "image_store.h"
#include "screenkey.h"

LOG_MODULE_REGISTER(cca_screenkey_images, CONFIG_CCA_SCREENKEY_LOG_LEVEL);

#define PROTOCOL_VERSION 1

#define UUID_ENCODE(n) BT_UUID_128_ENCODE(0x0827ac80 + (n), 0x0307, 0x42c3, 0xb805, 0xfba83eb951fa)

#define SERVICE_UUID BT_UUID_DECLARE_128(UUID_ENCODE(0))
#define CONTROL_UUID BT_UUID_DECLARE_128(UUID_ENCODE(1))
#define DATA_UUID BT_UUID_DECLARE_128(UUID_ENCODE(2))

enum opcode {
	OP_GET_INFO = 0x01,
	OP_GET_IMAGE = 0x02,
	OP_UPLOAD_BEGIN = 0x03,
	OP_UPLOAD_END = 0x04,
	OP_CLEAR = 0x05,
};

enum status {
	STATUS_OK = 0,
	STATUS_BAD_REQUEST = 1,
	STATUS_BAD_KEY = 2,
	STATUS_BAD_IMAGE = 3,
	STATUS_BAD_STATE = 4,
	STATUS_BAD_DATA = 5,
	STATUS_CRC_MISMATCH = 6,
	STATUS_FLASH_ERROR = 7,
};

/* Data writes start with the little-endian offset of their image bytes. */
#define DATA_HEADER_LEN 4
#define CONTROL_MAX_LEN 16

struct request {
	struct bt_conn *conn;
	uint8_t len;
	uint8_t data[CONTROL_MAX_LEN];
};

K_MSGQ_DEFINE(request_queue, sizeof(struct request), 4, 4);

enum upload_state {
	UPLOAD_IDLE,
	UPLOAD_ERASING,
	UPLOAD_RECEIVING,
	UPLOAD_FAILED,
};

/* The upload in progress. Guarded by upload_lock. */
static struct {
	enum upload_state state;
	struct bt_conn *conn;
	uint8_t key;
	uint8_t failure;
	uint32_t length;
	uint32_t crc;
	/* Image bytes received, and the prefix of them already in flash. */
	uint32_t received;
	uint32_t written;
	/* Received bytes not yet in flash; one SPI NOR page. */
	uint16_t fill;
	uint8_t page[256] __aligned(4);
} upload;

static K_MUTEX_DEFINE(upload_lock);

/* The ZMK connection parameters, restored after an upload. */
static const struct bt_le_conn_param *const idle_params =
	BT_LE_CONN_PARAM(CONFIG_BT_PERIPHERAL_PREF_MIN_INT, CONFIG_BT_PERIPHERAL_PREF_MAX_INT,
			 CONFIG_BT_PERIPHERAL_PREF_LATENCY, CONFIG_BT_PERIPHERAL_PREF_TIMEOUT);
/* No peripheral latency, so the host can stream data on every event. */
static const struct bt_le_conn_param *const upload_params =
	BT_LE_CONN_PARAM(CONFIG_BT_PERIPHERAL_PREF_MIN_INT, CONFIG_BT_PERIPHERAL_PREF_MAX_INT, 0,
			 CONFIG_BT_PERIPHERAL_PREF_TIMEOUT);

static ssize_t control_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			     const void *buf, uint16_t len, uint16_t offset, uint8_t flags);
static ssize_t data_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
			  uint16_t len, uint16_t offset, uint8_t flags);

BT_GATT_SERVICE_DEFINE(image_service, BT_GATT_PRIMARY_SERVICE(SERVICE_UUID),
		       BT_GATT_CHARACTERISTIC(CONTROL_UUID, BT_GATT_CHRC_WRITE | BT_GATT_CHRC_NOTIFY,
					      BT_GATT_PERM_WRITE_ENCRYPT, NULL, control_write,
					      NULL),
		       BT_GATT_CCC(NULL, BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT),
		       BT_GATT_CHARACTERISTIC(DATA_UUID, BT_GATT_CHRC_WRITE_WITHOUT_RESP,
					      BT_GATT_PERM_WRITE_ENCRYPT, NULL, data_write, NULL));

#define CONTROL_ATTR (&image_service.attrs[1])

static void reply(struct bt_conn *conn, const uint8_t *data, size_t len)
{
	const int err = bt_gatt_notify(conn, CONTROL_ATTR, data, len);

	if (err < 0) {
		LOG_WRN("Reply 0x%02x not sent (%d)", data[0], err);
	}
}

static void reply_status(struct bt_conn *conn, uint8_t op, uint8_t status)
{
	const uint8_t data[] = {op, status};

	reply(conn, data, sizeof(data));
}

static void reply_key_status(struct bt_conn *conn, uint8_t op, uint8_t status, uint8_t key)
{
	const uint8_t data[] = {op, status, key};

	reply(conn, data, sizeof(data));
}

/* Called with upload_lock held. Returns the key whose upload ended. */
static uint8_t upload_end_locked(void)
{
	const uint8_t key = upload.key;

	bt_conn_unref(upload.conn);
	upload.conn = NULL;
	upload.state = UPLOAD_IDLE;
	return key;
}

/* Called with upload_lock held. Abandons the upload; its slot stays empty. */
static void upload_abort_locked(void)
{
	struct bt_conn *conn = upload.conn;

	if (upload.state == UPLOAD_IDLE) {
		return;
	}
	(void)bt_conn_le_param_update(conn, idle_params);
	screenkey_redraw(upload_end_locked());
}

static void upload_fail_locked(uint8_t status)
{
	if (upload.state != UPLOAD_FAILED) {
		upload.state = UPLOAD_FAILED;
		upload.failure = status;
	}
}

static int upload_flush_locked(void)
{
	if (upload.fill == 0) {
		return 0;
	}

	/* Flash writes are whole words; erased flash already reads 0xff. */
	const size_t len = ROUND_UP(upload.fill, 4);
	int err;

	memset(&upload.page[upload.fill], 0xff, len - upload.fill);
	err = image_store_write(upload.key, upload.written, upload.page, len);
	if (err < 0) {
		return err;
	}
	upload.written += len;
	upload.fill = 0;
	return 0;
}

static int upload_append_locked(const uint8_t *data, size_t len)
{
	while (len > 0) {
		const size_t n = MIN(len, sizeof(upload.page) - upload.fill);

		memcpy(&upload.page[upload.fill], data, n);
		upload.fill += n;
		upload.received += n;
		data += n;
		len -= n;
		if (upload.fill == sizeof(upload.page)) {
			const int err = upload_flush_locked();

			if (err < 0) {
				return err;
			}
		}
	}
	return 0;
}

static void handle_get_info(const struct request *req)
{
	uint8_t data[13] = {OP_GET_INFO, STATUS_OK, PROTOCOL_VERSION, SCREENKEY_COUNT};

	sys_put_le16(SCREENKEY_WIDTH, &data[4]);
	sys_put_le16(SCREENKEY_HEIGHT, &data[6]);
	data[8] = IMAGE_FORMAT_RGB565;
	sys_put_le32(IMAGE_SIZE, &data[9]);
	reply(req->conn, data, sizeof(data));
}

static void handle_get_image(const struct request *req)
{
	const uint8_t key = req->data[1];
	uint8_t data[12] = {OP_GET_IMAGE, STATUS_OK, key};
	uint32_t length = 0;
	uint32_t crc = 0;

	data[3] = image_store_get(key, &length, &crc);
	sys_put_le32(length, &data[4]);
	sys_put_le32(crc, &data[8]);
	reply(req->conn, data, sizeof(data));
}

static void handle_upload_begin(const struct request *req)
{
	const uint8_t key = req->data[1];
	const uint8_t format = req->data[2];
	const uint32_t length = sys_get_le32(&req->data[3]);
	int err;

	if (format != IMAGE_FORMAT_RGB565 || length != IMAGE_SIZE) {
		reply_key_status(req->conn, OP_UPLOAD_BEGIN, STATUS_BAD_IMAGE, key);
		return;
	}

	k_mutex_lock(&upload_lock, K_FOREVER);
	upload_abort_locked();
	upload.state = UPLOAD_ERASING;
	upload.conn = bt_conn_ref(req->conn);
	upload.key = key;
	upload.length = length;
	upload.crc = sys_get_le32(&req->data[7]);
	upload.received = 0;
	upload.written = 0;
	upload.fill = 0;
	k_mutex_unlock(&upload_lock);

	/* Erasing takes a while; data writes are refused until it is done. */
	err = image_store_erase(key);

	k_mutex_lock(&upload_lock, K_FOREVER);
	if (upload.conn != req->conn || upload.state == UPLOAD_IDLE) {
		/* Aborted by a disconnect while erasing. */
		k_mutex_unlock(&upload_lock);
		return;
	}
	if (err < 0) {
		LOG_ERR("Erasing slot %u failed (%d)", key, err);
		upload_abort_locked();
		k_mutex_unlock(&upload_lock);
		reply_key_status(req->conn, OP_UPLOAD_BEGIN, STATUS_FLASH_ERROR, key);
		return;
	}
	if (upload.state == UPLOAD_ERASING) {
		upload.state = UPLOAD_RECEIVING;
	}
	k_mutex_unlock(&upload_lock);

	err = bt_conn_le_param_update(req->conn, upload_params);
	if (err < 0) {
		LOG_WRN("Requesting upload connection parameters failed (%d)", err);
	}
	reply_key_status(req->conn, OP_UPLOAD_BEGIN, STATUS_OK, key);
}

static void handle_upload_end(const struct request *req)
{
	uint8_t status = STATUS_OK;
	uint8_t key;
	int err;

	k_mutex_lock(&upload_lock, K_FOREVER);
	if (upload.conn != req->conn ||
	    (upload.state != UPLOAD_RECEIVING && upload.state != UPLOAD_FAILED)) {
		k_mutex_unlock(&upload_lock);
		reply_status(req->conn, OP_UPLOAD_END, STATUS_BAD_STATE);
		return;
	}
	if (upload.state == UPLOAD_FAILED) {
		status = upload.failure;
	} else if (upload.received != upload.length) {
		status = STATUS_BAD_DATA;
	} else if (upload_flush_locked() < 0) {
		status = STATUS_FLASH_ERROR;
	} else {
		err = image_store_commit(upload.key, upload.length, upload.crc);
		if (err == -EBADMSG) {
			status = STATUS_CRC_MISMATCH;
		} else if (err < 0) {
			status = STATUS_FLASH_ERROR;
		}
	}
	key = upload_end_locked();
	k_mutex_unlock(&upload_lock);

	(void)bt_conn_le_param_update(req->conn, idle_params);
	screenkey_redraw(key);
	reply_key_status(req->conn, OP_UPLOAD_END, status, key);
}

static void handle_clear(const struct request *req)
{
	const uint8_t key = req->data[1];
	int err;

	k_mutex_lock(&upload_lock, K_FOREVER);
	if (upload.state != UPLOAD_IDLE && upload.key == key) {
		upload_abort_locked();
	}
	k_mutex_unlock(&upload_lock);

	err = image_store_clear(key);
	screenkey_redraw(key);
	reply_key_status(req->conn, OP_CLEAR, err < 0 ? STATUS_FLASH_ERROR : STATUS_OK, key);
}

/* Check a request's length and key (byte 1 of every longer request), then run it. */
static void handle_request(const struct request *req)
{
	const uint8_t op = req->data[0];
	uint8_t expected_len;

	switch (op) {
	case OP_GET_INFO:
	case OP_UPLOAD_END:
		expected_len = 1;
		break;
	case OP_GET_IMAGE:
	case OP_CLEAR:
		expected_len = 2;
		break;
	case OP_UPLOAD_BEGIN:
		expected_len = 11;
		break;
	default:
		reply_status(req->conn, op, STATUS_BAD_REQUEST);
		return;
	}
	if (req->len != expected_len) {
		reply_status(req->conn, op, STATUS_BAD_REQUEST);
		return;
	}
	if (expected_len > 1 && req->data[1] >= SCREENKEY_COUNT) {
		reply_key_status(req->conn, op, STATUS_BAD_KEY, req->data[1]);
		return;
	}

	switch (op) {
	case OP_GET_INFO:
		handle_get_info(req);
		break;
	case OP_GET_IMAGE:
		handle_get_image(req);
		break;
	case OP_UPLOAD_BEGIN:
		handle_upload_begin(req);
		break;
	case OP_UPLOAD_END:
		handle_upload_end(req);
		break;
	case OP_CLEAR:
		handle_clear(req);
		break;
	}
}

static ssize_t control_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			     const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	struct request req;

	if (offset != 0) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}
	if (len == 0 || len > sizeof(req.data)) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	}
	req.conn = bt_conn_ref(conn);
	req.len = len;
	memcpy(req.data, buf, len);
	if (k_msgq_put(&request_queue, &req, K_NO_WAIT) < 0) {
		bt_conn_unref(conn);
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
	}
	return len;
}

static ssize_t data_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
			  uint16_t len, uint16_t offset, uint8_t flags)
{
	const uint8_t *bytes = buf;

	if (offset != 0 || len < DATA_HEADER_LEN) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	}

	k_mutex_lock(&upload_lock, K_FOREVER);
	if (upload.conn != conn || upload.state == UPLOAD_IDLE ||
	    upload.state == UPLOAD_FAILED) {
		/* Not ours, or the upload already failed: drop the data. */
	} else if (upload.state != UPLOAD_RECEIVING) {
		upload_fail_locked(STATUS_BAD_STATE);
	} else if (sys_get_le32(bytes) != upload.received ||
		   len - DATA_HEADER_LEN > upload.length - upload.received) {
		upload_fail_locked(STATUS_BAD_DATA);
	} else if (upload_append_locked(&bytes[DATA_HEADER_LEN], len - DATA_HEADER_LEN) < 0) {
		upload_fail_locked(STATUS_FLASH_ERROR);
	}
	k_mutex_unlock(&upload_lock);
	return len;
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	k_mutex_lock(&upload_lock, K_FOREVER);
	if (upload.state != UPLOAD_IDLE && upload.conn == conn) {
		screenkey_redraw(upload_end_locked());
	}
	k_mutex_unlock(&upload_lock);
}

BT_CONN_CB_DEFINE(image_service_conn_callbacks) = {
	.disconnected = disconnected,
};

static void image_service_thread(void)
{
	struct request req;

	while (true) {
		k_msgq_get(&request_queue, &req, K_FOREVER);
		handle_request(&req);
		bt_conn_unref(req.conn);
	}
}

K_THREAD_DEFINE(cca_screenkey_image_thread, CONFIG_CCA_SCREENKEY_IMAGES_THREAD_STACK_SIZE,
		image_service_thread, NULL, NULL, NULL, CONFIG_CCA_SCREENKEY_THREAD_PRIORITY, 0, 0);
