# ScreenKey tools

`screenkey.py` uploads images to the remote's ScreenKeys over BLE. It runs on Linux (BlueZ).

## Setup

```sh
pip install -r requirements.txt
```

SVG images also need `cairosvg` and the cairo library (`pip install cairosvg`, `apt install libcairo2`).

Pair the remote with the computer first, for example with `bluetoothctl`. The tool uses the existing connection.

## Usage

```sh
./screenkey.py info --address AA:BB:CC:DD:EE:FF
./screenkey.py upload --address AA:BB:CC:DD:EE:FF 0 power.png 1 ../keycaps/svg/home-svgrepo-com.svg
./screenkey.py clear --address AA:BB:CC:DD:EE:FF 2
./screenkey.py preview icon.svg preview.png
```

Images are scaled to fit 128x128 on `--background` (default white). Unchanged images are skipped unless `--force` is given. `preview` saves what a ScreenKey would show, without connecting.

## Protocol

GATT service `0827ac80-0307-42c3-b805-fba83eb951fa`. Both characteristics require an encrypted (bonded) link.

| Characteristic | UUID | Properties |
|---|---|---|
| Control | `0827ac81-0307-42c3-b805-fba83eb951fa` | Write, Notify |
| Data | `0827ac82-0307-42c3-b805-fba83eb951fa` | Write Without Response |

Integers are little-endian. ScreenKey `key` i shows image slot i, or a default face while the slot is empty. Slots persist across reboots.

### Control requests

Subscribe to Control notifications first. Each request written to Control gets one reply notification, `opcode status payload`. A failed request's reply may have no payload.

| Opcode | Request | Reply payload |
|---|---|---|
| `0x01` GET_INFO | `01` | `version:u8 keys:u8 width:u16 height:u16 format:u8 image_size:u32` |
| `0x02` GET_IMAGE | `02 key` | `key present:u8 length:u32 crc32:u32` |
| `0x03` UPLOAD_BEGIN | `03 key format:u8 length:u32 crc32:u32` | `key` |
| `0x04` UPLOAD_END | `04` | `key` |
| `0x05` CLEAR | `05 key` | `key` |

Statuses: 0 ok, 1 bad request, 2 bad key, 3 bad image (format or length), 4 bad state, 5 bad data (offset gap or wrong length), 6 CRC mismatch, 7 flash error.

Protocol version 1 has one image format, `0`: 128x128 RGB565, two bytes per pixel, most-significant byte first, rows top to bottom (32768 bytes).

### Uploading an image

1. `UPLOAD_BEGIN` erases the key's slot and replies when it is ready, which can take a few seconds.
2. Write the image to Data in order. Each write is `offset:u32` followed by image bytes. Offsets start at 0, and each continues where the previous write ended. The remote accepts an ATT MTU of up to 247, which leaves 240 image bytes per write.
3. `UPLOAD_END` checks the length and the CRC-32 (IEEE 802.3, as computed by zlib's `crc32`) of the stored image, then shows it. Errors in Data writes are reported here.

The key shows its old image until the upload ends. If the upload fails, or is abandoned by a disconnect, a new `UPLOAD_BEGIN` or a `CLEAR` of the same key, the slot is left empty and the key shows the default face. During an upload the remote requests zero peripheral latency, so data flows on every connection event, and restores its usual connection parameters afterwards.
