#!/usr/bin/env python3
"""Build lightweight TH08 ANM caches from the user's original PBGZ archive.

The ANM entry rectangles and scripts stay untouched. Only embedded THTX pixel
blocks are converted to ARGB4444 and, outside HUD/text atlases, downsampled by
2x2 averaging. The runtime's existing configure_texture() rescales sprites from
the original entry dimensions to these smaller pixel atlases.
"""
from __future__ import annotations

import argparse
import struct
from pathlib import Path

KEEP_FULL = {"text.anm", "ascii.anm", "capture.anm", "front.anm", "times.anm"}


def crypt(data: bytes, key: int, step: int, block: int, limit: int) -> bytes:
    out = bytearray(len(data))
    size = len(data)
    untouched = (size % block if size % block < block // 4 else 0) + (size & 1)
    remaining = size - untouched
    cursor = 0
    while remaining > 0 and limit > 0:
        amount = min(block, remaining)
        linear = 0
        for parity in (1, 2):
            for pos in range(amount - parity, -1, -2):
                out[cursor + pos] = data[cursor + linear] ^ key
                key = (key + step) & 255
                linear += 1
        cursor += amount
        remaining -= amount
        limit -= amount
    out[cursor:] = data[cursor:]
    return bytes(out)


class Lzss:
    def __init__(self) -> None:
        self.dictionary = bytearray(8192)

    def decode(self, data: bytes, capacity: int) -> bytes:
        cursor = 0
        head = 1
        mask = 0x80
        byte = 0
        out = bytearray()

        def bit() -> int:
            nonlocal cursor, mask, byte
            if mask == 0x80:
                byte = data[cursor] if cursor < len(data) else 0
                cursor += cursor < len(data)
            value = 1 if byte & mask else 0
            mask >>= 1
            if not mask:
                mask = 0x80
            return value

        def bits(count: int) -> int:
            value = 0
            for _ in range(count):
                value = (value << 1) | bit()
            return value

        def put(value: int) -> None:
            nonlocal head
            if len(out) >= capacity:
                raise ValueError("LZSS expansion overflow")
            out.append(value)
            self.dictionary[head] = value
            head = (head + 1) & 8191

        while True:
            if bit():
                put(bits(8))
            else:
                offset = bits(13)
                if not offset:
                    return bytes(out)
                for i in range(bits(4) + 3):
                    put(self.dictionary[(offset + i) & 8191])


def unwrap(data: bytes) -> bytes:
    if len(data) < 4 or data[:3] != b"edz":
        return data
    tags = [0x4D, 0x54, 0x41, 0x4A, 0x45, 0x57, 0x2D, 0x2A]
    params = [
        (0x1B, 0x37, 0x40, 0x2800),
        (0x51, 0xE9, 0x40, 0x3000),
        (0xC1, 0x51, 0x1400, 0x2000),
        (0x03, 0x19, 0x1400, 0x7800),
        (0xAB, 0xCD, 0x200, 0x1000),
        (0x12, 0x34, 0x400, 0x2800),
        (0x35, 0x97, 0x80, 0x2800),
        (0x99, 0x37, 0x400, 0x1000),
    ]
    if data[3] not in tags:
        return data
    return crypt(data[4:], *params[tags.index(data[3])])


class Archive:
    def __init__(self, path: Path) -> None:
        self.data = path.read_bytes()
        if self.data[:4] != b"PBGZ":
            raise ValueError("Not a TH08 PBGZ archive")
        header = crypt(self.data[4:16], 0x1B, 0x37, 12, 0x400)
        count, offset, unpacked = struct.unpack("<III", header)
        count -= 123456
        offset -= 345678
        unpacked -= 567891
        codec = Lzss()
        table = codec.decode(crypt(self.data[offset:], 0x3E, 0x9B, 0x80, 0x400), unpacked)
        self.codec = codec
        self.entries: dict[str, tuple[int, int, int]] = {}
        cursor = 0
        raw = []
        for _ in range(count):
            end = table.index(0, cursor)
            name = table[cursor:end].decode("ascii")
            cursor = end + 1
            start, size, _unknown = struct.unpack_from("<III", table, cursor)
            cursor += 12
            raw.append((name, start, size))
        for i, (name, start, size) in enumerate(raw):
            end_offset = raw[i + 1][1] if i + 1 < len(raw) else offset
            self.entries[name.lower()] = (start, size, end_offset - start)

    def read(self, name: str) -> bytes:
        start, size, compressed = self.entries[name.lower()]
        decoded = self.codec.decode(self.data[start:start + compressed], size)
        if len(decoded) != size:
            raise ValueError(f"Archive payload length mismatch: {name}")
        return unwrap(decoded)


# ANM/THTX formats: bytes per pixel, red/green/blue/alpha masks and shifts.
FORMATS = {
    0: (4, 255, 255, 255, 255, 16, 8, 0, 24),
    1: (4, 255, 255, 255, 255, 16, 8, 0, 24),
    2: (2, 31, 31, 31, 1, 10, 5, 0, 15),
    3: (2, 31, 63, 31, 0, 11, 5, 0, 0),
    4: (3, 255, 255, 255, 0, 16, 8, 0, 0),
    5: (2, 15, 15, 15, 15, 8, 4, 0, 12),
}


def convert_thtx(thtx: bytes, halve: bool) -> bytes:
    if len(thtx) < 16 or thtx[:4] != b"THTX":
        raise ValueError("Invalid THTX")
    source_format = struct.unpack_from("<H", thtx, 6)[0]
    width, height = struct.unpack_from("<HH", thtx, 8)
    pixel_size = struct.unpack_from("<I", thtx, 12)[0]
    if source_format not in FORMATS or 16 + pixel_size > len(thtx):
        raise ValueError("Unsupported THTX")
    bpp, rm, gm, bm, am, rs, gs, bs, ashift = FORMATS[source_format]
    if width * height * bpp > pixel_size:
        raise ValueError("Truncated THTX pixels")
    source = thtx[16:16 + width * height * bpp]
    factor = 4 if halve else 1
    out_width = max(1, width // factor)
    out_height = max(1, height // factor)
    output = bytearray(out_width * out_height * 2)

    def pixel(x: int, y: int) -> tuple[int, int, int, int]:
        x = min(x, width - 1)
        y = min(y, height - 1)
        offset = (y * width + x) * bpp
        value = int.from_bytes(source[offset:offset + bpp], "little")
        r = ((value >> rs) & rm) * 255 // rm
        g = ((value >> gs) & gm) * 255 // gm
        b = ((value >> bs) & bm) * 255 // bm
        a = ((value >> ashift) & am) * 255 // am if am else 255
        return r, g, b, a

    for y in range(out_height):
        for x in range(out_width):
            if halve:
                samples = [pixel(x * factor + dx, y * factor + dy)
                           for dy in range(factor) for dx in range(factor)]
                count = factor * factor
                r = sum(p[0] for p in samples) // count
                g = sum(p[1] for p in samples) // count
                b = sum(p[2] for p in samples) // count
                a = sum(p[3] for p in samples) // count
            else:
                r, g, b, a = pixel(x, y)
            value = ((a * 15 // 255) << 12) | ((r * 15 // 255) << 8) | ((g * 15 // 255) << 4) | (b * 15 // 255)
            struct.pack_into("<H", output, (y * out_width + x) * 2, value)
    header = bytearray(thtx[:16])
    struct.pack_into("<H", header, 6, 5)
    struct.pack_into("<HH", header, 8, out_width, out_height)
    struct.pack_into("<I", header, 12, len(output))
    return bytes(header) + bytes(output)


def repack_anm(data: bytes, name: str) -> tuple[bytes, int, int]:
    halve = name.lower() not in KEEP_FULL
    entries = []
    converted = 0
    retained = 0
    base = 0
    while base < len(data):
        if len(data) - base < 64:
            raise ValueError(f"Truncated ANM entry: {name}")
        next_entry = struct.unpack_from("<I", data, base + 56)[0]
        span = next_entry or len(data) - base
        entry = data[base:base + span]
        embedded = entry[52] != 0
        new_entry = entry
        if embedded:
            offset = struct.unpack_from("<I", entry, 48)[0]
            if offset + 16 <= span and entry[offset:offset + 4] == b"THTX":
                pixel_size = struct.unpack_from("<I", entry, offset + 12)[0]
                end = offset + 16 + pixel_size
                if end == span:
                    new_entry = entry[:offset] + convert_thtx(entry[offset:end], halve)
                    converted += 1
                else:
                    retained += 1
        entries.append(bytearray(new_entry))
        if not next_entry:
            break
        base += next_entry
    for i, entry in enumerate(entries):
        struct.pack_into("<I", entry, 56, len(entry) if i + 1 < len(entries) else 0)
    return b"".join(bytes(entry) for entry in entries), converted, retained


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("archive", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--only", nargs="*", help="Only convert these ANM names")
    parser.add_argument("--pack", type=Path, help="Also write one flash-mappable resource pack")
    args = parser.parse_args()
    archive = Archive(args.archive)
    args.output.mkdir(parents=True, exist_ok=True)
    total_before = 0
    total_after = 0
    packed_entries = []
    for name in sorted(archive.entries):
        if not name.endswith(".anm") or (args.only and name not in args.only):
            continue
        original = archive.read(name)
        packed, converted, retained = repack_anm(original, name)
        (args.output / name).write_bytes(packed)
        packed_entries.append((name.encode("ascii"), packed))
        total_before += len(original)
        total_after += len(packed)
        print(f"{name}: {len(original)} -> {len(packed)} bytes, textures={converted}, non-tail={retained}")
    if args.pack:
        args.pack.parent.mkdir(parents=True, exist_ok=True)
        with args.pack.open("wb") as output:
            output.write(b"TH08LITE")
            output.write(struct.pack("<I", len(packed_entries)))
            for name, data in packed_entries:
                output.write(struct.pack("<HI", len(name), len(data)))
                output.write(name)
                output.write(data)
        print(f"PACK {args.pack}: {args.pack.stat().st_size} bytes, {len(packed_entries)} files")
    print(f"TOTAL {total_before} -> {total_after} bytes ({total_after * 100 // max(1, total_before)}%)")


if __name__ == "__main__":
    main()
