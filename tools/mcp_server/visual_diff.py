"""Pure-stdlib PNG encoding, decoding, and screenshot comparison for the MCP server.

Provides a minimal 8-bit PNG codec (color types 2=RGB and 6=RGBA, scanline
filters 0-4) plus :func:`compare_png_bytes`, which powers the
``game_compare_screenshot`` MCP tool. Standard library only -- no Pillow or numpy.
"""
from __future__ import annotations

import struct
import zlib

__all__ = ["encode_png_rgba", "decode_png_rgba", "compare_png_bytes"]

_PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def _png_chunk(ctype: bytes, data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + ctype + data + struct.pack(">I", zlib.crc32(ctype + data) & 0xFFFFFFFF)


def encode_png_rgba(width: int, height: int, rgba: bytes | bytearray | memoryview) -> bytes:
    """Encode an 8-bit RGBA pixel buffer into a valid PNG byte stream."""
    if width <= 0 or height <= 0:
        raise ValueError("PNG dimensions must be positive")
    row_bytes = width * 4
    expected = row_bytes * height
    view = memoryview(rgba)
    if len(view) != expected:
        raise ValueError(f"expected {expected} RGBA bytes for {width}x{height}, got {len(view)}")

    raw = bytearray(height * (row_bytes + 1))
    dst = memoryview(raw)
    stride = row_bytes + 1
    for y in range(height):
        # Leading byte at y * stride stays 0 (PNG filter None).
        dst[y * stride + 1 : (y + 1) * stride] = view[y * row_bytes : (y + 1) * row_bytes]

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return _PNG_SIGNATURE + _png_chunk(b"IHDR", ihdr) + _png_chunk(b"IDAT", zlib.compress(raw)) + _png_chunk(b"IEND", b"")


def _parse_png_chunks(data: bytes) -> tuple[int, int, int, bytearray]:
    if len(data) < len(_PNG_SIGNATURE) or not data.startswith(_PNG_SIGNATURE):
        raise ValueError("not a PNG: bad signature")

    width = height = bit_depth = color_type = interlace = 0
    has_ihdr = False
    idat = bytearray()
    pos = len(_PNG_SIGNATURE)
    total = len(data)

    while pos + 8 <= total:
        (length,) = struct.unpack(">I", data[pos : pos + 4])
        ctype = data[pos + 4 : pos + 8]
        chunk_end = pos + 8 + length
        if chunk_end + 4 > total:
            raise ValueError("truncated PNG chunk")
        cdata = data[pos + 8 : chunk_end]
        pos = chunk_end + 4

        if ctype == b"IHDR":
            if has_ihdr:
                raise ValueError("duplicate IHDR chunk")
            if length != 13:
                raise ValueError("IHDR chunk must be 13 bytes")
            width, height, bit_depth, color_type, _compression, _filter, interlace = struct.unpack(
                ">IIBBBBB", cdata
            )
            has_ihdr = True
        elif ctype == b"IDAT":
            idat += cdata
        elif ctype == b"IEND":
            break

    if not has_ihdr:
        raise ValueError("missing IHDR chunk")
    if width == 0 or height == 0:
        raise ValueError("PNG dimensions must be positive")
    if bit_depth != 8:
        raise ValueError(f"only 8-bit PNGs are supported (got bit depth {bit_depth})")
    if color_type not in (2, 6):
        raise ValueError(f"only RGB (2) and RGBA (6) color types are supported (got {color_type})")
    if interlace:
        raise ValueError("interlaced PNGs are not supported")
    if not idat:
        raise ValueError("missing IDAT chunk")

    return width, height, color_type, idat


def _paeth_predictor(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _unfilter_scanline(
    filter_type: int, src: memoryview, prev: bytearray | memoryview, channels: int, row_bytes: int
) -> bytearray:
    row = bytearray(src)
    if filter_type == 1:  # Sub
        for i in range(channels, row_bytes):
            row[i] = (row[i] + row[i - channels]) & 0xFF
    elif filter_type == 2:  # Up
        for i in range(row_bytes):
            row[i] = (row[i] + prev[i]) & 0xFF
    elif filter_type == 3:  # Average
        for i in range(row_bytes):
            left = row[i - channels] if i >= channels else 0
            row[i] = (row[i] + ((left + prev[i]) >> 1)) & 0xFF
    elif filter_type == 4:  # Paeth
        for i in range(row_bytes):
            left = row[i - channels] if i >= channels else 0
            up_left = prev[i - channels] if i >= channels else 0
            row[i] = (row[i] + _paeth_predictor(left, prev[i], up_left)) & 0xFF
    elif filter_type != 0:
        raise ValueError(f"unknown PNG scanline filter {filter_type}")
    return row


def decode_png_rgba(png_bytes: bytes) -> tuple[int, int, bytes]:
    """Decode an 8-bit PNG into ``(width, height, rgba_pixels)``.

    Supports color type 2 (RGB, alpha forced to 255) and 6 (RGBA), and all
    five scanline filters (None, Sub, Up, Average, Paeth).
    """
    width, height, color_type, idat = _parse_png_chunks(bytes(png_bytes))
    channels = 3 if color_type == 2 else 4
    row_bytes = width * channels

    try:
        raw = zlib.decompress(idat)
    except zlib.error as exc:
        raise ValueError(f"IDAT decompression failed: {exc}") from exc

    expected_len = height * (row_bytes + 1)
    if len(raw) != expected_len:
        raise ValueError(f"decompressed IDAT is {len(raw)} bytes, expected {expected_len}")

    raw_view = memoryview(raw)
    out = bytearray(width * height * 4)
    if channels == 3:
        out[3::4] = b"\xff" * (width * height)

    prev: bytearray | memoryview = bytearray(row_bytes)
    stride = row_bytes + 1
    rgba_stride = width * 4

    for y in range(height):
        row_start = y * stride
        filter_type = raw_view[row_start]
        src_row = raw_view[row_start + 1 : row_start + stride]
        dst_base = y * rgba_stride

        if filter_type == 0:
            row_data: bytearray | memoryview = src_row
        else:
            row_data = _unfilter_scanline(filter_type, src_row, prev, channels, row_bytes)
        prev = row_data

        if channels == 4:
            out[dst_base : dst_base + rgba_stride] = row_data
        else:
            dst_end = dst_base + rgba_stride
            out[dst_base : dst_end : 4] = row_data[0::3]
            out[dst_base + 1 : dst_end : 4] = row_data[1::3]
            out[dst_base + 2 : dst_end : 4] = row_data[2::3]

    return width, height, bytes(out)


def _png_dimensions(data: bytes) -> tuple[int, int] | None:
    """IHDR dimensions without decoding pixels, or None when the header is not a readable IHDR."""
    if len(data) < 29 or not data.startswith(_PNG_SIGNATURE) or data[12:16] != b"IHDR":
        return None
    width, height = struct.unpack(">II", data[16:24])
    if width == 0 or height == 0:
        return None
    return width, height


def compare_png_bytes(
    actual_png: bytes,
    golden_png: bytes,
    tolerance: int = 0,
    max_diff_ratio: float = 0.0,
) -> dict:
    """Compare two PNG images pixel-by-pixel.

    A pixel counts as different when *any* of its RGBA channels differs from
    the golden image by more than ``tolerance``. ``match`` is true when the
    dimensions agree and ``diff_pixels / total_pixels <= max_diff_ratio``.
    """
    if actual_png == golden_png:
        dimensions = _png_dimensions(actual_png)
        if dimensions is not None:
            return {
                "match": True,
                "dimensions_match": True,
                "diff_pixels": 0,
                "total_pixels": dimensions[0] * dimensions[1],
                "diff_ratio": 0.0,
                "max_channel_diff": 0,
            }

    actual_w, actual_h, actual_px = decode_png_rgba(actual_png)
    total_pixels = actual_w * actual_h

    golden_w, golden_h, golden_px = decode_png_rgba(golden_png)
    if (actual_w, actual_h) != (golden_w, golden_h):
        return {
            "match": False,
            "dimensions_match": False,
            "diff_pixels": total_pixels,
            "total_pixels": total_pixels,
            "diff_ratio": 1.0 if total_pixels else 0.0,
            "max_channel_diff": 255,
        }

    if actual_px == golden_px:
        return {
            "match": True,
            "dimensions_match": True,
            "diff_pixels": 0,
            "total_pixels": total_pixels,
            "diff_ratio": 0.0,
            "max_channel_diff": 0,
        }

    diff_pixels = 0
    max_channel_diff = 0
    # Cast RGBA buffers to 32-bit unsigned ints: pixel equality and max per-channel diff
    # are byte-order-symmetric, and skipping unchanged pixels in 1 comparison is ~6x faster.
    av = memoryview(actual_px).cast("I")
    gv = memoryview(golden_px).cast("I")

    for y in range(actual_h):
        start = y * actual_w
        end = start + actual_w
        a_row = av[start:end]
        g_row = gv[start:end]
        if a_row == g_row:
            continue
        for ap, gp in zip(a_row, g_row):
            if ap == gp:
                continue
            pixel_max = max(
                abs((ap & 0xFF) - (gp & 0xFF)),
                abs(((ap >> 8) & 0xFF) - ((gp >> 8) & 0xFF)),
                abs(((ap >> 16) & 0xFF) - ((gp >> 16) & 0xFF)),
                abs(((ap >> 24) & 0xFF) - ((gp >> 24) & 0xFF)),
            )
            if pixel_max > max_channel_diff:
                max_channel_diff = pixel_max
            if pixel_max > tolerance:
                diff_pixels += 1

    diff_ratio = diff_pixels / total_pixels if total_pixels else 0.0
    return {
        "match": diff_ratio <= max_diff_ratio,
        "dimensions_match": True,
        "diff_pixels": diff_pixels,
        "total_pixels": total_pixels,
        "diff_ratio": diff_ratio,
        "max_channel_diff": max_channel_diff,
    }
