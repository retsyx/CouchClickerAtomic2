#!/usr/bin/env python3
"""Upload images to the Couch Clicker's ScreenKeys over BLE.

Runs on Linux (BlueZ). The remote must already be paired with this computer;
the tool uses the existing connection. The protocol is described in README.md.
"""

from __future__ import annotations

import argparse
import asyncio
import io
import struct
import sys
import time
import warnings
import zlib
from pathlib import Path

from bleak import BleakClient
from bleak.backends.device import BLEDevice
from bleak.exc import BleakError
from PIL import Image, ImageOps

SERVICE_UUID = "0827ac80-0307-42c3-b805-fba83eb951fa"
CONTROL_UUID = "0827ac81-0307-42c3-b805-fba83eb951fa"
DATA_UUID = "0827ac82-0307-42c3-b805-fba83eb951fa"

OP_GET_INFO = 0x01
OP_GET_IMAGE = 0x02
OP_UPLOAD_BEGIN = 0x03
OP_UPLOAD_END = 0x04
OP_CLEAR = 0x05

STATUS_NAMES = {
    1: "bad request",
    2: "bad key",
    3: "bad image",
    4: "bad state",
    5: "bad data",
    6: "CRC mismatch",
    7: "flash error",
}

FORMAT_RGB565 = 0
WIDTH = HEIGHT = 128

# An ATT write carries MTU - 3 bytes; data writes start with a 4-byte offset.
ATT_WRITE_OVERHEAD = 3
DATA_HEADER_LEN = 4


class ScreenKeyError(Exception):
    pass


def load_image(path: Path, background: str) -> Image.Image:
    """Fit an image (SVG needs cairosvg) onto a 128x128 background."""
    if path.suffix.lower() == ".svg":
        try:
            import cairosvg
        except (ImportError, OSError) as error:
            raise ScreenKeyError("SVG images need cairosvg and the cairo library") from error
        image = Image.open(io.BytesIO(cairosvg.svg2png(url=str(path), output_width=WIDTH * 4)))
    else:
        image = Image.open(path)
    image = ImageOps.contain(image.convert("RGBA"), (WIDTH, HEIGHT), Image.Resampling.LANCZOS)
    canvas = Image.new("RGBA", (WIDTH, HEIGHT), background)
    canvas.alpha_composite(image, ((WIDTH - image.width) // 2, (HEIGHT - image.height) // 2))
    return canvas.convert("RGB")


def to_rgb565(image: Image.Image) -> bytes:
    """128x128 RGB565, most-significant byte first, rows top to bottom."""
    rgb = image.tobytes()
    out = bytearray()
    for i in range(0, len(rgb), 3):
        r, g, b = rgb[i], rgb[i + 1], rgb[i + 2]
        out += ((r >> 3) << 11 | (g >> 2) << 5 | b >> 3).to_bytes(2, "big")
    return bytes(out)


def from_rgb565(data: bytes) -> Image.Image:
    rgb = bytearray()
    for i in range(0, len(data), 2):
        value = int.from_bytes(data[i : i + 2], "big")
        rgb += bytes(
            ((value >> 11) * 255 // 31, (value >> 5 & 63) * 255 // 63, (value & 31) * 255 // 31)
        )
    return Image.frombytes("RGB", (WIDTH, HEIGHT), bytes(rgb))


class ScreenKeys:
    def __init__(self, client: BleakClient) -> None:
        self.client = client
        self.replies: asyncio.Queue[bytes] = asyncio.Queue()

    async def start(self) -> None:
        await self.client.start_notify(
            CONTROL_UUID, lambda _, data: self.replies.put_nowait(bytes(data))
        )

    async def request(self, payload: bytes, timeout: float = 5.0) -> bytes:
        """Send a control request and return its reply, minus opcode and status."""
        while not self.replies.empty():
            self.replies.get_nowait()
        await self.client.write_gatt_char(CONTROL_UUID, payload, response=True)
        reply = await asyncio.wait_for(self.replies.get(), timeout)
        if len(reply) < 2 or reply[0] != payload[0]:
            raise ScreenKeyError(f"unexpected reply {reply.hex()} to {payload.hex()}")
        if reply[1] != 0:
            raise ScreenKeyError(STATUS_NAMES.get(reply[1], f"status {reply[1]}"))
        return reply[2:]

    async def info(self) -> dict:
        version, keys, width, height, fmt, size = struct.unpack(
            "<BBHHBI", await self.request(bytes([OP_GET_INFO]))
        )
        return dict(version=version, keys=keys, width=width, height=height, format=fmt, size=size)

    async def image(self, key: int) -> tuple[bool, int, int]:
        """Return (present, length, crc32) for the key's image slot."""
        _, present, length, crc = struct.unpack(
            "<BBII", await self.request(bytes([OP_GET_IMAGE, key]))
        )
        return bool(present), length, crc

    async def upload(self, key: int, data: bytes, chunk: int) -> None:
        begin = struct.pack("<BBBII", OP_UPLOAD_BEGIN, key, FORMAT_RGB565, len(data), zlib.crc32(data))
        # Erasing the slot can take a few seconds.
        await self.request(begin, timeout=30)
        for offset in range(0, len(data), chunk):
            payload = struct.pack("<I", offset) + data[offset : offset + chunk]
            await self.client.write_gatt_char(DATA_UUID, payload, response=False)
        await self.request(bytes([OP_UPLOAD_END]), timeout=10)

    async def clear(self, key: int) -> None:
        await self.request(bytes([OP_CLEAR, key]), timeout=10)


async def connect(address: str, adapter: str) -> BleakClient:
    if sys.platform.startswith("linux"):
        # A paired remote is normally connected to BlueZ as a keyboard and so not
        # advertising. Address it by its BlueZ object path instead of scanning.
        path = f"/org/bluez/{adapter}/dev_{address.upper().replace(':', '_')}"
        client = BleakClient(BLEDevice(address.upper(), None, {"path": path}))
    else:
        client = BleakClient(address)
    await client.connect()
    return client


async def chunk_size(client: BleakClient) -> int:
    """Image bytes per data write, from the negotiated ATT MTU."""
    backend = client._backend
    if hasattr(backend, "_acquire_mtu"):  # BlueZ only reports the MTU this way.
        await backend._acquire_mtu()
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")
        mtu = client.mtu_size
    return mtu - ATT_WRITE_OVERHEAD - DATA_HEADER_LEN


async def run(args: argparse.Namespace) -> None:
    client = await connect(args.address, args.adapter)
    try:
        keys = ScreenKeys(client)
        await keys.start()
        info = await keys.info()
        if info["format"] != FORMAT_RGB565 or (info["width"], info["height"]) != (WIDTH, HEIGHT):
            raise ScreenKeyError(f"unsupported ScreenKeys: {info}")

        if args.command == "info":
            print(f"Protocol {info['version']}, {info['keys']} ScreenKeys, "
                  f"{info['width']}x{info['height']} RGB565")
            for key in range(info["keys"]):
                present, length, crc = await keys.image(key)
                print(f"  Key {key}: " + (f"image, {length} bytes, CRC {crc:08x}" if present
                                          else "empty (default face)"))

        elif args.command == "upload":
            chunk = await chunk_size(client)
            for key, path, data in args.images:
                present, length, crc = await keys.image(key)
                if present and (length, crc) == (len(data), zlib.crc32(data)) and not args.force:
                    print(f"Key {key}: {path} is already there")
                    continue
                start = time.monotonic()
                await keys.upload(key, data, chunk)
                seconds = time.monotonic() - start
                print(f"Key {key}: uploaded {path} in {seconds:.1f} s "
                      f"({len(data) / seconds / 1024:.1f} KB/s, {chunk}-byte writes)")

        elif args.command == "clear":
            for key in args.keys:
                await keys.clear(key)
                print(f"Key {key}: cleared")
    finally:
        await client.disconnect()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command", required=True)

    def ble_command(name: str, help: str) -> argparse.ArgumentParser:
        command = sub.add_parser(name, help=help)
        command.add_argument("--address", required=True, help="remote's Bluetooth address")
        command.add_argument("--adapter", default="hci0", help="BlueZ adapter (default hci0)")
        return command

    ble_command("info", help="show the ScreenKeys and their images")
    upload = ble_command("upload", help="upload images: KEY IMAGE [KEY IMAGE ...]")
    upload.add_argument("images", nargs="+", metavar="KEY IMAGE")
    upload.add_argument("--background", default="white",
                        help="color behind transparent or non-square images (default white)")
    upload.add_argument("--force", action="store_true", help="upload even if unchanged")
    clear = ble_command("clear", help="clear images, showing the default face")
    clear.add_argument("keys", nargs="+", type=int, metavar="KEY")
    preview = sub.add_parser("preview", help="save an image as a ScreenKey would show it")
    preview.add_argument("image", type=Path)
    preview.add_argument("output", type=Path)
    preview.add_argument("--background", default="white")

    args = parser.parse_args()
    if args.command == "upload":
        values = args.images
        if len(values) % 2 or not all(v.isdigit() for v in values[::2]):
            parser.error("upload expects KEY IMAGE pairs")
    try:
        if args.command == "preview":
            from_rgb565(to_rgb565(load_image(args.image, args.background))).save(args.output)
            return 0
        if args.command == "upload":
            # Convert every image before connecting, so a bad file fails fast.
            args.images = [
                (int(key), Path(path), to_rgb565(load_image(Path(path), args.background)))
                for key, path in zip(values[::2], values[1::2])
            ]
        asyncio.run(run(args))
    except (asyncio.TimeoutError, TimeoutError):
        print("error: timed out waiting for the remote", file=sys.stderr)
        return 1
    except (ScreenKeyError, BleakError, OSError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
