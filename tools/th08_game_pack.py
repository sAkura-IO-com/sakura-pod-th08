#!/usr/bin/env python3
"""Build the compact sprite/font pack used by the new SakuraPod danmaku engine.

Reads the user's own `th08.dat` (PBGZ) and emits a flat binary pack:

    magic  "DMPK"
    u16    version (1)
    u16    entry_count
    u32    pack_size
    u32    font_offset        (offset of the bitmap font block, 0 = none)
    u32    reserved
    entry_count * PackEntry (32 bytes)
    ...                pixel / mask blobs, 4-byte aligned
    ...                font block

PackEntry:
    char name[16]
    u16  width, height
    u32  pixel_offset     (RGB565, big endian, w*h*2 bytes)
    u32  mask_offset      (1 byte per pixel, 0 = fully opaque)
    u8   flags
    u8   pad[3]

The font block:
    u16 glyph_count
    u16 glyph_w, glyph_h, first_char
    then glyph_count * (glyph_w * glyph_h) mask bytes.

Usage:
    python tools/th08_game_pack.py th08.dat --out components/danmaku/assets/game_pack.bin
"""
from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, str(Path(__file__).resolve().parent))
from th08_light_assets import Archive, FORMATS  # noqa: E402

MAGIC = b"DMPK"
VERSION = 1
ALIGN = 4

# Sound effects embedded as 44.1 kHz stereo s16le PCM. Names are the runtime
# identifiers used by the engine.
SFX = {
    "sfx_shot": "se_tan00.wav",
    "sfx_hit": "se_damage00.wav",
    "sfx_enemy_death": "se_enep00.wav",
    "sfx_item": "se_item00.wav",
    "sfx_pdeath": "se_pldead00.wav",
    "sfx_bomb": "se_kira00.wav",
    "sfx_graze": "se_graze.wav",
    "sfx_spell": "se_timeout.wav",
    "sfx_power": "se_powerup.wav",
    "sfx_select": "se_select00.wav",
    "sfx_ok": "se_ok00.wav",
}


# ---------------------------------------------------------------------------
# ANM decoding
# ---------------------------------------------------------------------------

def decode_anm_pixels(entry: bytes) -> Image.Image | None:
    """Decode the embedded THTX texture of one ANM entry into an RGBA image."""
    if not entry[52]:
        return None
    offset = struct.unpack_from("<I", entry, 48)[0]
    span = len(entry)
    if offset + 16 > span or entry[offset:offset + 4] != b"THTX":
        return None
    source_format = struct.unpack_from("<H", entry, offset + 6)[0]
    width, height = struct.unpack_from("<HH", entry, offset + 8)
    pixel_size = struct.unpack_from("<I", entry, offset + 12)[0]
    if source_format not in FORMATS or offset + 16 + pixel_size > span:
        return None
    bpp, rm, gm, bm, am, rs, gs, bs, ash = FORMATS[source_format]
    if width * height * bpp > pixel_size:
        return None
    raw = entry[offset + 16:offset + 16 + width * height * bpp]
    image = Image.new("RGBA", (width, height))
    pixels = image.load()
    for y in range(height):
        row = y * width
        for x in range(width):
            o = (row + x) * bpp
            value = int.from_bytes(raw[o:o + bpp], "little")
            r = ((value >> rs) & rm) * 255 // rm
            g = ((value >> gs) & gm) * 255 // gm
            b = ((value >> bs) & bm) * 255 // bm
            a = ((value >> ash) & am) * 255 // am if am else 255
            pixels[x, y] = (r, g, b, a)
    return image


def anm_entries(data: bytes):
    """Yield (entry_bytes, sprite_rects) for every texture entry of an ANM."""
    base = 0
    while base < len(data):
        sprite_count, _script_count, next_offset = struct.unpack_from("<III", data, base)
        span = next_offset or len(data) - base
        entry = data[base:base + span]
        rects = []
        for i in range(sprite_count):
            offset = struct.unpack_from("<I", entry, 64 + i * 4)[0]
            if offset + 20 > len(entry):
                break
            _sid, x, y, w, h = struct.unpack_from("<Iffff", entry, offset)
            rects.append((int(round(x)), int(round(y)), int(round(w)), int(round(h))))
        yield entry, rects
        if not next_offset:
            break
        base += next_offset


class Anm:
    def __init__(self, archive: Archive, name: str):
        self.name = name
        data = archive.read(name)
        entry, rects = next(anm_entries(data))
        self.image = decode_anm_pixels(entry)
        if self.image is None:
            raise ValueError(f"{name}: no embedded texture")
        self.rects = rects

    def sprite(self, index: int) -> Image.Image:
        x, y, w, h = self.rects[index]
        return self.image.crop((x, y, x + w, y + h))


# Animation sheets for the ANM runtime (run-time key -> th08.dat file).
ANM_KEYS = (
    ("en", "enemy.anm"),
    ("s1", "stg1enm.anm"), ("s2", "stg2enm.anm"), ("s3", "stg3enm.anm"),
    ("s4a", "stg4aenm.anm"), ("s4b", "stg4benm.anm"),
    ("s5", "stg5enm.anm"), ("s6", "stg6enm.anm"), ("s7", "stg7enm.anm"),
    ("s8", "stg8enm.anm"),
    ("al", "stgenm_al.anm"), ("rm", "stgenm_rm.anm"), ("sk", "stgenm_sk.anm"),
    ("ym", "stgenm_ym.anm"), ("yy", "stgenm_yy.anm"), ("yk", "stgenm_yk.anm"),
    # stage title cards (text sprites + fade in/out scripts)
    ("t1", "stg1txt.anm"), ("t2", "stg2txt.anm"), ("t3", "stg3txt.anm"),
    ("t4a", "stg4atxt.anm"), ("t4b", "stg4btxt.anm"), ("t5", "stg5txt.anm"),
    ("t6", "stg6txt.anm"), ("t7", "stg7txt.anm"), ("t8", "stg8txt.anm"),
)


def add_anm_pack(pack: "Pack", archive: Archive, key: str, name: str,
                 scale: float = 1.0) -> int:
    """Pack one ANM file: every sprite as its own entry + a script blob.

    Blob layout (`anm_<key>`): u16 sprite_count, u16 script_count,
    u32 offsets[script_count] (from blob start), then the raw script blocks.
    Sprite entries are named `an<key>_<index>` and match the sprite order.
    """
    start = len(pack.entries)
    data = archive.read(name)
    entry, rects = next(anm_entries(data))
    atlas = decode_anm_pixels(entry)
    if atlas is None:
        raise ValueError(f"{name}: no embedded texture")
    ns, nt = struct.unpack_from("<II", entry, 0)
    for i, (x, y, w, h) in enumerate(rects):
        if i >= ns or w <= 0 or h <= 0:
            continue
        crop = atlas.crop((x, y, x + w, y + h))
        if scale < 1.0:
            nw = max(1, int(round(w * scale)))
            nh = max(1, int(round(h * scale)))
            crop = crop.resize((nw, nh), Image.LANCZOS)
        pack.add(f"an{key}_{i}", crop, threshold=96, bitmask=True)
    blocks: list[bytes] = []
    for i in range(nt):
        off = struct.unpack_from("<I", entry, 64 + ns * 4 + i * 8 + 4)[0]
        cur = off
        while True:
            op, size = struct.unpack_from("<hH", entry, cur)
            if op == -1:
                cur += 8
                break
            if size < 8:
                raise ValueError(f"{name}: bad script {i}")
            cur += size
        blocks.append(entry[off:cur])
    blob = bytearray(struct.pack("<HH", ns, nt))
    cursor = 4 + 4 * nt
    for b in blocks:
        blob += struct.pack("<I", cursor)
        cursor += len(b)
    for b in blocks:
        blob += b
    pack.add_blob(f"anm_{key}", bytes(blob))
    return len(pack.entries) - start


FACE_KEYS = (
    ("f_rm", "face_rm00.anm"), ("f_yk", "face_yk00.anm"),
    ("f_mr", "face_mr00.anm"), ("f_al", "face_al00.anm"),
    ("f_sk", "face_sk00.anm"), ("f_rs", "face_rs00.anm"),
    ("f_ym", "face_ym00.anm"), ("f_yy", "face_yy00.anm"),
    ("f_s01", "face_st01.anm"), ("f_s02", "face_st02.anm"),
    ("f_s03", "face_st03.anm"), ("f_s4a", "face_st04a.anm"),
    ("f_s4b", "face_st04b.anm"), ("f_s05", "face_st05.anm"),
    ("f_s05b", "face_st05b.anm"), ("f_s06", "face_st06.anm"),
    ("f_s07", "face_st07.anm"), ("f_s08m", "face_st08m.anm"),
    ("f_s08", "face_st08.anm"),
)
# Dialogue portrait sprites are stored at this fraction of the original
# 126x254 / 254x254 size (the runtime draws them back up with nearest-neighbour
# scaling; keeps the SD pack inside PSRAM). Keep in sync with FACE_SCALE in
# dm_game.cpp.
FACE_SCALE = 0.45


def anm_entry_list(data: bytes):
    """Yield (entry, rects, ns, nt) per texture entry (next offset at +56)."""
    base = 0
    while base + 64 <= len(data):
        head = data[base:base + 64]
        ns, nt = struct.unpack_from("<II", head, 0)
        next_offset = struct.unpack_from("<I", head, 56)[0]
        span = next_offset or len(data) - base
        if span < 64 or base + span > len(data):
            break
        ent = data[base:base + span]
        rects = []
        for i in range(ns):
            o = struct.unpack_from("<I", ent, 64 + i * 4)[0]
            if o + 20 > len(ent):
                break
            _sid, x, y, w, h = struct.unpack_from("<Iffff", ent, o)
            rects.append((int(round(x)), int(round(y)), int(round(w)), int(round(h))))
        yield ent, rects, ns, nt
        if not next_offset:
            break
        base += next_offset


def _face_pix565(img: Image.Image) -> bytes:
    w, h = img.size
    out = bytearray(w * h * 2)
    px = img.load()
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
            v = ((v & 0xFF) << 8) | (v >> 8)
            struct.pack_into("<H", out, (y * w + x) * 2, v)
    return bytes(out)


def _face_bitmask(img: Image.Image, threshold: int = 96) -> bytes:
    w, h = img.size
    stride = (w + 7) >> 3
    bits = bytearray(stride * h)
    px = img.load()
    for y in range(h):
        for x in range(w):
            if px[x, y][3] >= threshold:
                bits[y * stride + (x >> 3)] |= 0x80 >> (x & 7)
    return bytes(bits)


def add_face_pack(pack: "Pack", archive: Archive, key: str, name: str,
                  scale: float = FACE_SCALE) -> int:
    """Pack one dialogue `face_*.anm`: downscaled portrait sprites + scripts.

    Blob `fce_<key>`: u16 sprite_count, u16 script_count,
    u32 offset[scripts], then sprite table (12 bytes each: u16 w, u16 h,
    u32 pix, u32 mask) with offsets relative to the blob, script bytes, pixel data and
    1-bit masks. Script indices match the original file (dropped big-portrait
    scripts become immediate static stubs); sprite indices are remapped.
    """
    start = len(pack.entries)
    data = archive.read(name)
    sprites = []   # (x, y, w, h, atlas)
    scripts = []   # raw script blocks in file order
    for ent, rects, ns, nt in anm_entry_list(data):
        atlas = decode_anm_pixels(ent)
        if atlas is None:
            raise ValueError(f"{name}: entry has no texture")
        for i in range(ns):
            x, y, w, h = rects[i]
            sprites.append((x, y, w, h, atlas))
        for i in range(nt):
            o = struct.unpack_from("<I", ent, 64 + ns * 4 + i * 8 + 4)[0]
            cur = o
            while True:
                op, size = struct.unpack_from("<hH", ent, cur)
                if op == -1:
                    cur += 8
                    break
                if size < 8:
                    raise ValueError(f"{name}: bad script {i}")
                cur += size
            scripts.append(ent[o:cur])
    remap: dict[int, int] = {}
    kept: list[tuple[Image.Image, int, int]] = []
    for old, (x, y, w, h, atlas) in enumerate(sprites):
        if not ((w <= 128) or (w == 254 and h == 254)):
            continue
        if w <= 0 or h <= 0:
            continue
        remap[old] = len(kept)
        nw = max(1, int(round(w * scale)))
        nh = max(1, int(round(h * scale)))
        img = atlas.crop((x, y, x + w, y + h)).resize((nw, nh), Image.LANCZOS)
        kept.append((img, nw, nh))
    new_scripts: list[bytes] = []
    for blk in scripts:
        out = bytearray(blk)
        drop = False
        cur = 0
        while True:
            op, size = struct.unpack_from("<hH", blk, cur)
            if op == -1:
                break
            if op == 3 and size >= 12:
                old = struct.unpack_from("<i", blk, cur + 8)[0]
                if old in remap:
                    struct.pack_into("<i", out, cur + 8, remap[old])
                else:
                    drop = True
            cur += size
        if drop:
            # static end: keeps an idle (invisible) VM, nothing drawn
            new_scripts.append(struct.pack("<hHhH", 2, 8, 0, 0) +
                               struct.pack("<hHhH", -1, 8, 0, 0))
        else:
            new_scripts.append(bytes(out))
    sc = len(new_scripts)
    spn = len(kept)
    header_len = 4 + 4 * sc + 12 * spn
    payload = bytearray()
    script_offsets = []
    for b in new_scripts:
        script_offsets.append(header_len + len(payload))
        payload += b

    def align4() -> None:
        while (header_len + len(payload)) % 4:
            payload.append(0)

    pix_offsets = []
    for img, nw, nh in kept:
        align4()
        pix_offsets.append(header_len + len(payload))
        payload += _face_pix565(img)
    mask_offsets = []
    for img, nw, nh in kept:
        align4()
        mask_offsets.append(header_len + len(payload))
        payload += _face_bitmask(img)
    header = bytearray(struct.pack("<HH", spn, sc))
    for so in script_offsets:
        header += struct.pack("<I", so)
    for i, (img, nw, nh) in enumerate(kept):
        header += struct.pack("<HHII", nw, nh, pix_offsets[i], mask_offsets[i])
    pack.add_blob(f"fce_{key}", bytes(header) + bytes(payload))
    return len(pack.entries) - start


# ---------------------------------------------------------------------------
# Pack writer
# ---------------------------------------------------------------------------

def add_staff_pack(pack: "Pack", archive: Archive) -> int:
    """Pack staff01.anm into one self-contained blob `staff_anm`.

    Layout matches face ANM blobs: u16 sprite_count, u16 script_count, u32 script
    offsets (from blob start), then 12-byte sprite records (w, h, pix_off, mask_off)
    followed by script bytes, RGB565 pixels and 1-bit masks. All 13 sprites keep
    their original global index 0..12 and all scripts keep indices 0..7 so the
    original `@a slot, script, sprite` arguments map 1:1.
    """
    data = archive.read("staff01.anm")
    sprites = []   # (x, y, w, h, atlas)
    scripts = []
    for ent, rects, ns, nt in anm_entry_list(data):
        atlas = decode_anm_pixels(ent)
        if atlas is None:
            raise ValueError("staff01.anm: entry has no texture")
        for i in range(ns):
            x, y, w, h = rects[i]
            sprites.append((x, y, w, h, atlas))
        for i in range(nt):
            o = struct.unpack_from("<I", ent, 64 + ns * 4 + i * 8 + 4)[0]
            cur = o
            while True:
                op, size = struct.unpack_from("<hH", ent, cur)
                if op == -1:
                    cur += 8
                    break
                if size < 8:
                    raise ValueError("staff01.anm: bad script")
                cur += size
            scripts.append(ent[o:cur])
    # Remap script sprite-select instructions (op 3) identity (indices unchanged)
    new_scripts = [bytes(b) for b in scripts]
    sc = len(new_scripts)
    kept = []
    for x, y, w, h, atlas in sprites:
        img = atlas.crop((x, y, x + w, y + h)).convert("RGBA")
        alpha = img.getchannel("A").point(lambda v: 255 if v >= 10 else 0)
        bb = alpha.getbbox()
        if bb is not None:
            bx0 = max(0, bb[0] - 2); by0 = max(0, bb[1] - 2)
            bx1 = min(img.width, bb[2] + 2); by1 = min(img.height, bb[3] + 2)
            if bx1 > bx0 and by1 > by0:
                img = img.crop((bx0, by0, bx1, by1))
        nw, nh = img.size
        kept.append((img, nw, nh))
    spn = len(kept)
    header_len = 4 + 4 * sc + 12 * spn
    payload = bytearray()
    script_offsets = []
    for b in new_scripts:
        script_offsets.append(header_len + len(payload))
        payload += b

    def align4() -> None:
        while (header_len + len(payload)) % 4:
            payload.append(0)

    pix_offsets = []
    for img, nw, nh in kept:
        align4()
        pix_offsets.append(header_len + len(payload))
        payload += _face_pix565(img)
    mask_offsets = []
    for img, nw, nh in kept:
        align4()
        mask_offsets.append(header_len + len(payload))
        payload += _face_bitmask(img)
    header = bytearray(struct.pack("<HH", spn, sc))
    for so in script_offsets:
        header += struct.pack("<I", so)
    for i, (img, nw, nh) in enumerate(kept):
        header += struct.pack("<HHII", nw, nh, pix_offsets[i], mask_offsets[i])
    pack.add_blob("staff_anm", bytes(header) + bytes(payload))
    return spn


class Pack:
    def __init__(self) -> None:
        # (name, w, h, pixel bytes, mask payload, flags)
        self.entries: list[tuple[str, int, int, bytes, bytes | None, int]] = []

    def add(self, name: str, image: Image.Image, *, threshold: int = 80,
            swap: bool = True, bitmask: bool = False) -> None:
        image = image.convert("RGBA")
        w, h = image.size
        if not w or not h:
            return
        src = image.load()
        color = bytearray(w * h * 2)
        has_alpha = image.getchannel("A").getextrema()[0] < 255
        if has_alpha and bitmask:
            stride = (w + 7) >> 3
            mask = bytearray(stride * h)
        elif has_alpha:
            mask = bytearray(w * h)
        else:
            mask = None
        any_transparent = False
        for y in range(h):
            for x in range(w):
                r, g, b, a = src[x, y]
                value = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
                if swap:
                    value = ((value & 0xFF) << 8) | (value >> 8)
                struct.pack_into("<H", color, (y * w + x) * 2, value)
                if mask is not None:
                    if a >= threshold:
                        if bitmask:
                            mask[y * stride + (x >> 3)] |= 0x80 >> (x & 7)
                        else:
                            mask[y * w + x] = 1
                    else:
                        any_transparent = True
        if mask is not None and not any_transparent:
            mask = None
        flag = 1 if (bitmask and mask is not None) else 0
        self.entries.append((name, w, h, bytes(color),
                             bytes(mask) if mask else None, flag))

    def add_blob(self, name: str, data: bytes) -> None:
        # Blob entries reuse the sprite table: w == 0xFFFF marks raw bytes,
        # pixel_offset points at the payload and mask_offset stores its size.
        aligned = bytearray(data)
        while len(aligned) % ALIGN:
            aligned += b"\0"
        self.entries.append((name, 0xFFFF, 0,
                             bytes(aligned),
                             struct.pack("<I", len(data)), 0))

    def build(self) -> bytes:
        header_size = 24
        entry_size = 32
        offset = header_size + entry_size * len(self.entries)
        blobs = bytearray()
        table = bytearray()
        seen_sprites: dict[tuple, tuple[int, int]] = {}
        for name, w, h, color, mask, flag in self.entries:
            is_blob = w == 0xFFFF
            if not is_blob:
                key = (bytes(color), bytes(mask) if mask is not None else None, flag)
                prev = seen_sprites.get(key)
                if prev is not None:
                    table += struct.pack("<16sHHII", name.encode("ascii")[:15],
                                         w, h, prev[0], prev[1])
                    table += struct.pack("<B3s", flag, b"\0\0\0")
                    continue
            if offset % ALIGN:
                pad = ALIGN - offset % ALIGN
                blobs += b"\0" * pad
                offset += pad
            pixel_offset = offset
            blobs += color
            offset += len(color)
            mask_offset = 0
            if is_blob:
                mask_offset = struct.unpack("<I", mask)[0]
                table += struct.pack("<16sHHII", name.encode("ascii")[:15], w, h,
                                     pixel_offset, mask_offset)
                table += struct.pack("<B3s", 0, b"\0\0\0")
                continue
            if mask is not None:
                if offset % ALIGN:
                    pad = ALIGN - offset % ALIGN
                    blobs += b"\0" * pad
                    offset += pad
                mask_offset = offset
                blobs += mask
                offset += len(mask)
            raw_name = name.encode("ascii")[:15]
            table += struct.pack("<16sHHII", raw_name, w, h, pixel_offset, mask_offset)
            table += struct.pack("<B3s", flag, b"\0\0\0")
            seen_sprites[(bytes(color), bytes(mask) if mask is not None else None, flag)] = (pixel_offset, mask_offset)
        header = MAGIC + struct.pack("<HHIIII", VERSION, len(self.entries),
                                     offset, 0, 0, 0)
        assert len(header) == header_size
        return header + bytes(table) + bytes(blobs)


# ---------------------------------------------------------------------------
# Font baking
# ---------------------------------------------------------------------------

def decode_wav(wav: bytes) -> tuple[int, int, list[int]]:
    """Return (sample_rate, channels, mono s16 samples)."""
    if wav[:4] != b"RIFF" or wav[8:12] != b"WAVE":
        raise ValueError("not a RIFF WAVE file")
    pos = 12
    fmt_tag = channels = bits = 0
    rate = 0
    data_chunk = b""
    while pos + 8 <= len(wav):
        cid = wav[pos:pos + 4]
        csz = struct.unpack_from("<I", wav, pos + 4)[0]
        body = wav[pos + 8:pos + 8 + csz]
        if cid == b"fmt " and len(body) >= 16:
            fmt_tag, channels, rate, _br, _ba, bits = struct.unpack_from("<HHIIHH", body, 0)
        elif cid == b"data":
            data_chunk = body
        pos += 8 + csz + (csz & 1)
    if fmt_tag != 1 or channels not in (1, 2) or bits not in (8, 16) or rate <= 0 or not data_chunk:
        raise ValueError(f"unsupported wav fmt={fmt_tag} ch={channels} bits={bits} rate={rate}")
    nframes = len(data_chunk) // (channels * (bits // 8))
    out: list[int] = []
    if bits == 16:
        vals = struct.unpack_from(f"<{nframes * channels}h", data_chunk, 0)
        if channels == 2:
            for i in range(0, len(vals), 2):
                out.append((vals[i] + vals[i + 1]) // 2)
        else:
            out = list(vals)
    else:
        for i in range(nframes):
            if channels == 2:
                a = int(data_chunk[i * 2]) - 128
                b = int(data_chunk[i * 2 + 1]) - 128
                out.append((a + b) * 128)
            else:
                out.append((int(data_chunk[i]) - 128) * 256)
    return rate, 1, out


def to_mono_22050_s16le(wav: bytes, target_rate: int = 22050) -> bytes:
    rate, _ch, samples = decode_wav(wav)
    if not samples:
        return b""
    if rate == target_rate:
        return struct.pack(f"<{len(samples)}h", *samples)
    out_n = max(1, int(len(samples) * target_rate // rate))
    res: list[int] = []
    ratio = rate / float(target_rate)
    for i in range(out_n):
        pos = i * ratio
        i0 = int(pos)
        f = pos - i0
        i1 = min(i0 + 1, len(samples) - 1)
        v = samples[i0] * (1.0 - f) + samples[i1] * f
        res.append(max(-32768, min(32767, int(v))))
    return struct.pack(f"<{len(res)}h", *res)


def parse_bgm_table(archive: Archive, path: str) -> bytes:
    """Pack 36-byte records: name[16], start, total(pcm bytes), intro, rate, bps.

    Raw thbgm.fmt records are 52 bytes (from offset 0, optional trailing bytes):
    +16 start in thbgm.dat, +20 loop virtual end, +24 intro loop byte offset,
    +28 on-disk PCM byte length, +36 rate, +40 bytes per second.
    """
    data = archive.read(path)
    records = []
    for i in range(len(data) // 52):
        chunk = data[i * 52:(i + 1) * 52]
        raw_name = chunk[:16].split(b"\0")[0]
        try:
            name = raw_name.decode("ascii")
        except UnicodeDecodeError:
            continue
        if not name:
            continue
        start = struct.unpack_from("<I", chunk, 16)[0]
        pcm_size = struct.unpack_from("<I", chunk, 28)[0]
        intro = struct.unpack_from("<I", chunk, 24)[0]
        rate = struct.unpack_from("<I", chunk, 36)[0]
        bps = struct.unpack_from("<I", chunk, 40)[0]
        if intro >= pcm_size:
            intro = 0
        records.append(struct.pack("<16sIIIII", name.encode("ascii")[:15],
                                   start, pcm_size, intro, rate, bps))
    return struct.pack("<I", len(records)) + b"".join(records)


def bake_font(path: str, cell_w: int, cell_h: int, size: int) -> bytes:
    """Bake printable ASCII into fixed 1bpp cells.

    The whole set is drawn once on a baseline-aligned canvas and the cells are
    cropped with a fixed vertical offset so descenders stay inside the cell.
    """
    font = ImageFont.truetype(path, size)
    first, last = 32, 128
    columns = last - first
    canvas_w = columns * cell_w
    canvas = Image.new("L", (canvas_w, cell_h + 8), 0)
    draw = ImageDraw.Draw(canvas)
    for i, code in enumerate(range(first, last)):
        draw.text((i * cell_w, 0), chr(code), fill=255, font=font, anchor="lt")
    crop_top = 0
    glyphs = bytearray()
    for i in range(columns):
        cell = canvas.crop((i * cell_w, crop_top, (i + 1) * cell_w, crop_top + cell_h))
        data = cell.tobytes()
        glyphs += bytes(1 if v >= 96 else 0 for v in data)
    header = struct.pack("<HHHB", last - first, cell_w, cell_h, first)
    return header + bytes(glyphs)



# ---------------------------------------------------------------------------
# Spell card table + CJK glyphs
# ---------------------------------------------------------------------------

CJK_FONT = "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf"


def build_spell_table(archive: Archive) -> tuple[bytes, str]:
    """Decode every op122 spell declaration (GBK localized names/owners)."""
    from th08_ecl import Ecl  # local import to keep startup light
    spells: dict[int, tuple[str, str, int, int]] = {}
    for name in sorted(archive.entries):
        if not name.endswith(".ecl"):
            continue
        try:
            ecl = Ecl(archive.read(name))
        except Exception:
            continue
        for sub in ecl.subs:
            for ins in sub:
                if ins.opcode != 122 or len(ins.args) < 58:
                    continue
                raw = b"".join(int(a).to_bytes(4, "little") for a in ins.args)
                portrait, number, bonus = struct.unpack_from("<hHI", raw, 0)
                raw_name = bytes(b ^ 0xAA for b in raw[8:56]).split(b"\0")[0]
                raw_owner = bytes(b ^ 0xBB for b in raw[56:104]).split(b"\0")[0]
                text = raw_name.decode("gb18030", "replace")
                owner = raw_owner.decode("gb18030", "replace")
                spells.setdefault(number, (text, owner, bonus, portrait))
    records = bytearray(struct.pack("<I", len(spells)))
    chars: set[str] = set()
    for number in sorted(spells):
        text, owner, bonus, portrait = spells[number]
        nb = text.encode("utf-8")[:63]
        ob = owner.encode("utf-8")[:31]
        chars |= set(text) | set(owner)
        records += struct.pack("<HHI64s32s", number, portrait & 0xFFFF,
                               bonus & 0xFFFFFFFF, nb, ob)
    return bytes(records), "".join(sorted(c for c in chars if ord(c) >= 128))


def bake_cjk_glyphs(chars: str, cell: int = 14, size: int = 13) -> bytes:
    from PIL import Image, ImageDraw, ImageFont
    font = ImageFont.truetype(CJK_FONT, size)
    stride = (cell * cell + 7) // 8
    out = bytearray(struct.pack("<HHH", cell, cell, len(chars)))
    for ch in chars:
        canvas = Image.new("L", (cell, cell), 0)
        draw = ImageDraw.Draw(canvas)
        draw.text((0, -1), ch, fill=255, font=font, anchor="la")
        data = canvas.tobytes()
        bits = bytearray(stride)
        for i, v in enumerate(data):
            if v >= 96:
                bits[i >> 3] |= 0x80 >> (i & 7)
        out += struct.pack("<I", ord(ch))
        out += bits
    return bytes(out)


MSG_TABLE = (
    ("msg1a", "msg1b", "msg1c", "msg1d"),
    ("msg2a", "msg2b", "msg2c", "msg2d"),
    ("msg3a", "msg3b", "msg3c", "msg3d"),
    ("msg4dm", "msg4ab", "msg4ac", "msg4dm"),
    ("msg4ba", "msg4dm", "msg4dm", "msg4bd"),
    ("msg5a", "msg5b", "msg5c", "msg5d"),
    ("msg6a", "msg6b", "msg6c", "msg6d"),
    ("msg7a", "msg7b", "msg7c", "msg7d"),
    ("msg8a", "msg8b", "msg8c", "msg8d"),
)


def _msg_text(data: bytes, offset: int, size: int, prefix: int) -> str:
    raw = bytes(b ^ 0x77 for b in data[offset:offset + size][prefix:])
    text = raw.split(b"\0")[0].decode("gb18030", "replace")
    return "".join(c for c in text if ord(c) >= 32)


def compile_message(data: bytes) -> tuple[bytes, set[str]]:
    """Compile one msg*.dat into a simplified UTF-8 programme (DLG1)."""
    count = struct.unpack_from("<I", data, 0)[0]
    offsets = list(struct.unpack_from("<%dI" % count, data, 4))
    chars: set[str] = set()
    entries = []
    for idx, start in enumerate(offsets):
        end = offsets[idx + 1] if idx + 1 < count else len(data)
        body = bytearray()
        p = start
        while p + 4 <= end:
            time, op, size = struct.unpack_from("<HBB", data, p)
            args = data[p + 4:p + 4 + size]
            nxt = p + 4 + size
            if op in (3, 16, 19, 20):
                text = _msg_text(data, p + 4, size, 4 if op == 3 else 0)
                chars |= set(text)
                text = text.strip()
                if op == 3:
                    line_index = 0
                    color = 0
                    if len(args) >= 4:
                        color = struct.unpack_from("<h", args, 0)[0]
                        line_index = struct.unpack_from("<h", args, 2)[0]
                    line_index = max(0, min(3, line_index))
                    color = max(0, min(3, color))
                    payload = bytes([line_index, color]) + text.encode("utf-8")[:250]
                else:
                    payload = text.encode("utf-8")[:250]
                body += struct.pack("<HBB", time, op, len(payload)) + payload
            elif op in (4, 21, 7):
                val = struct.unpack_from("<i", args + b"\0\0\0\0", 0)[0] if size < 4 else struct.unpack_from("<i", args, 0)[0]
                payload = struct.pack("<i", val)
                body += struct.pack("<HBB", time, op, 4) + payload
            elif op in (1, 2, 5, 15, 17):
                # Portrait ops keep their raw payload: op1/2/5 = 4 bytes,
                # op17 = 8 bytes, op15 = 20 bytes.
                need = 20 if op == 15 else (8 if op == 17 else 4)
                raw = (args + b"\0" * need)[:need]
                body += struct.pack("<HBB", time, op, need) + raw
            elif op in (13, 18):
                # Skippable / TextboxVisible: single flag byte.
                payload = bytes([(args[0] if size > 0 else 0) & 0xFF])
                body += struct.pack("<HBB", time, op, 1) + payload
            elif op == 14:
                # FadeScreen: i32 frames, u32 colour, i32 priority.
                raw = (args + b"\0" * 12)[:12]
                body += struct.pack("<HBB", time, op, 12) + raw
            elif op in (0, 6, 8, 9, 10, 11, 12, 22):
                body += struct.pack("<HBB", time, op, 0)
            else:
                # nop (keep timing slot so sequences stay aligned)
                body += struct.pack("<HBB", time, 255, 0)
            p = nxt
            if op == 0:
                break
        entries.append(bytes(body))
    table_size = 4 + 4 + 4 + count * 4
    cursor = table_size
    table = bytearray()
    bodies = bytearray()
    for body in entries:
        table += struct.pack("<I", cursor)
        bodies += body
        cursor += len(body)
    header = b"DLG1" + struct.pack("<II", count, cursor)
    return bytes(header + table + bodies), chars


def build_dialogues(archive: Archive) -> tuple[list[tuple[str, bytes]], set[str]]:
    blobs = []
    chars: set[str] = set()
    seen = set()
    for row in MSG_TABLE:
        for stem in row:
            if stem in seen:
                continue
            seen.add(stem)
            name = stem + ".dat"
            if name not in archive.entries:
                continue
            blob, more = compile_message(archive.read(name))
            chars |= more
            blobs.append(("dlg_" + stem, blob))
    return blobs, chars


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

def _encode_rgb565_be(img: Image.Image) -> bytes:
    w, h = img.size
    rgb = img.convert("RGB").tobytes()
    r_tab = [(r >> 3) << 11 for r in range(256)]
    g_tab = [(g >> 2) << 5 for g in range(256)]
    b_tab = [(b >> 3) for b in range(256)]
    vals = [r_tab[x] | g_tab[y] | b_tab[z]
            for x, y, z in zip(rgb[0::3], rgb[1::3], rgb[2::3])]
    out = bytearray(4 + w * h * 2)
    struct.pack_into("<HH", out, 0, w, h)
    struct.pack_into(">%dH" % (w * h), out, 4, *vals)
    return bytes(out)


def build_route_backgrounds(archive: Archive) -> list[tuple[str, bytes]]:
    from PIL import ImageStat
    cache: dict = {}

    def get_sprite(fn, sid):
        key = (fn, sid)
        if key in cache:
            return cache[key]
        for ent, rects, ns, nt in anm_entry_list(archive.read(fn)):
            img = decode_anm_pixels(ent)
            if img is None:
                continue
            for i, r in enumerate(rects):
                so = struct.unpack_from("<I", ent, 64 + i * 4)[0]
                s = struct.unpack_from("<I", ent, so)[0]
                if s == sid:
                    crop = img.crop((r[0], r[1], min(img.width, r[0] + r[2]),
                                     min(img.height, r[1] + r[3])))
                    cache[key] = crop
                    return crop
        raise RuntimeError(f"sprite {fn} sid {sid} not found")

    def compose(src, lum=38.0, rmul=1.0, gmul=1.0, bmul=1.0):
        inner = src.resize((384, 448), Image.LANCZOS).convert("RGB")
        if (rmul, gmul, bmul) != (1.0, 1.0, 1.0):
            r, g, b = inner.split()
            r = r.point(lambda v: min(255, int(v * rmul)))
            g = g.point(lambda v: min(255, int(v * gmul)))
            b = b.point(lambda v: min(255, int(v * bmul)))
            inner = Image.merge("RGB", (r, g, b))
        inner = inner.resize((394, 460), Image.LANCZOS)
        m = sum(ImageStat.Stat(inner).mean) / 3.0
        gain = max(0.5, min(2.6, lum / max(1.0, m)))
        inner = inner.point(lambda v: max(0, min(255, int(v * gain))))
        canvas = Image.new("RGB", (460, 460), (0, 0, 0))
        canvas.paste(inner, (33, 0))
        return canvas

    out = [compose(get_sprite("stg1bg.anm", 0), 34.0)]
    can = get_sprite("stg2bg.anm", 0)
    pw, ph = can.size
    c = Image.new("RGBA", (384, 448), (10, 12, 32, 255))
    for ty in range(0, 448, max(40, ph - 14)):
        for tx in range(0, 384, max(40, pw - 14)):
            layer = Image.new("RGBA", (384, 448), (0, 0, 0, 0))
            layer.paste(can, (tx, ty))
            c = Image.alpha_composite(c, layer)
    glow = Image.new("RGBA", (384, 448), (0, 0, 0, 0))
    gp = glow.load()
    for y in range(35, 185):
        for x in range(225, 375):
            d = ((x - 300) ** 2 + (y - 110) ** 2) ** 0.5
            if d < 68:
                gp[x, y] = (215, 225, 255, int(170 * max(0.0, 1 - d / 68.0) ** 2))
    out.append(compose(Image.alpha_composite(c, glow).convert("RGB"), 34.0))
    out.append(compose(get_sprite("stg3bg.anm", 2), 32.0, 0.75, 0.9, 1.35))
    out.append(compose(get_sprite("stg4abg.anm", 0), 34.0, 0.8, 1.0, 0.9))
    out.append(compose(get_sprite("stg4abg.anm", 4), 40.0))
    out.append(compose(get_sprite("stg5bg.anm", 0), 44.0))
    out.append(compose(get_sprite("stg6bg.anm", 7), 36.0))
    out.append(compose(get_sprite("stg6bg.anm", 8), 42.0))
    ex_src = get_sprite("stg8bg.anm", 0).convert("RGB").resize((384, 448), Image.LANCZOS)
    exr, exg, exb = ex_src.resize((394, 460), Image.LANCZOS).split()
    exr = exr.point(lambda v: min(255, int(v * 1.8)))
    exg = exg.point(lambda v: min(255, int(v * 0.75)))
    exb = exb.point(lambda v: min(255, int(v * 0.35)))
    ex_im = Image.merge("RGB", (exr, exg, exb))
    ex_m = sum(ImageStat.Stat(ex_im).mean) / 3.0
    ex_g = max(0.5, min(3.5, 48.0 / max(1.0, ex_m)))
    ex_im = ex_im.point(lambda v: max(0, min(255, int(v * ex_g))))
    ex_can = Image.new("RGB", (460, 460), (0, 0, 0))
    ex_can.paste(ex_im, (33, 0))
    out.append(ex_can)
    return [(f"bgr_{i}", _encode_rgb565_be(out[i])) for i in range(9)]


END_TYPES = {
    "END": 0, "TEXT": 1, "BG": 2, "WAIT": 3, "PAGE": 4, "MUSIC": 5,
    "MFADE": 6, "FADE": 7, "SCROLL": 8, "SETY": 9, "CLR": 10, "CHAIN": 11,
    "STAFF": 12, "ALPHA": 13, "SPEED": 14, "VM_A": 15,
}


def _end_index_for_name(basename: str) -> int:
    base = basename[:-4] if basename.endswith(".end") else basename
    if base.startswith("end") and len(base) >= 7:
        team = int(base[3:5])
        suf = base[5]
        return team * 3 + {"a": 0, "b": 1, "c": 2}.get(suf, 0)
    if base == "staff00b":
        return 13
    return 12


def _to_halfwidth(s: str) -> str:
    out = []
    for ch in s:
        code = ord(ch)
        if 0xFF01 <= code <= 0xFF5E:
            out.append(chr(code - 0xFEE0))
        elif code == 0x3000:
            out.append(" ")
        else:
            out.append(ch)
    return "".join(out)


def build_endings(archive: Archive):
    from io import BytesIO
    story_names = []
    for team in range(4):
        for suf in ("a", "b", "c"):
            story_names.append(f"end0{team}{suf}.end")
    all_names = story_names + ["staff00.end", "staff00b.end"]
    extra_chars: set[str] = set()
    endcg_blobs: dict[str, bytes] = {}
    all_cmds: list[bytes] = []
    index_table = []

    def emit(etype, a=0, b=0, text=""):
        raw_text = text.encode("utf-8")[:120]
        while raw_text:
            try:
                raw_text.decode("utf-8")
                break
            except UnicodeDecodeError:
                raw_text = raw_text[:-1]
        buf = bytes(struct.pack("<Iii120s", END_TYPES[etype], a, b, raw_text))
        all_cmds.append(buf)

    staff_lines = [
        "TEAM SHANGHAI ALICE", "PROGRAM / SCENARIO", "ZUN",
        "MUSIC", "ZUN (上海爱丽丝幻乐团)", "GRAPHICS", "ZUN / STAFF",
        "SUPPORT", "TOUHOU PROJECT", "CHARACTER DESIGN", "ZUN",
        "SPECIAL THANKS", "ALL PLAYERS", "THANK YOU FOR PLAYING!",
    ]

    for name in all_names:
        raw_text = archive.read(name).decode("gb18030", "replace")
        raw_toks = [t.lstrip("\r\n") for t in raw_text.split("\0")]
        toks = [t for t in raw_toks if t.strip()]
        start_idx = len(all_cmds)
        arity = {"@V": 1, "@r": 1, "@s": 1, "@w": 1, "@a": 2}
        i = 0
        last_wait = 200
        while i < len(toks):
            t = toks[i]
            if not t.startswith("@"):
                clean = _to_halfwidth(t.rstrip())
                extra_chars.update(clean)
                if clean.strip():
                    emit("TEXT", text=clean)
                i += 1
                continue
            cmd2 = t[:2]
            arg_str = t[2:].strip()
            n_bare = arity.get(cmd2, 0)
            bares = []
            for k in range(1, n_bare + 1):
                if i + k < len(toks) and toks[i + k].strip().lstrip("-").isdigit():
                    bares.append(int(toks[i + k].strip()))
                else:
                    bares.append(0)
            i += 1 + n_bare

            if cmd2 == "@m":
                stem = arg_str.rsplit("/", 1)[-1]
                if stem.endswith(".mid"):
                    stem = stem[:-4]
                emit("MUSIC", text=stem)
            elif cmd2 == "@2":
                emit("FADE", 1, int(arg_str or 0))
            elif cmd2 == "@3":
                emit("FADE", 3, int(arg_str or 0))
            elif cmd2 == "@M":
                emit("MFADE", int(arg_str or 1))
            elif cmd2 == "@z":
                emit("END")
            elif cmd2 == "@w":
                frames = int(arg_str or bares[0] or 120)
                last_wait = max(30, min(3600, frames))
                emit("WAIT", last_wait)
            elif cmd2 == "@b":
                bn = arg_str.rsplit("/", 1)[-1]
                if bn not in endcg_blobs and bn in archive.entries:
                    im = Image.open(BytesIO(archive.read(bn))).convert("RGB")
                    w0, h0 = im.size
                    target_ratio = 394.0 / 460.0
                    if w0 / float(h0) > target_ratio:
                        nw = int(h0 * target_ratio)
                        im = im.crop(((w0 - nw) // 2, 0, (w0 - nw) // 2 + nw, h0))
                    else:
                        nh = int(w0 / target_ratio)
                        y0 = max(0, (h0 - nh) // 3)
                        im = im.crop((0, y0, w0, y0 + nh))
                    im = im.resize((394, 460), Image.LANCZOS)
                    im = im.point(lambda v: int(v * 0.88))
                    endcg_blobs["endcg_" + bn[:-4]] = _encode_rgb565_be(im)
                emit("BG", text="endcg_" + bn[:-4])
            elif cmd2 == "@v":
                try:
                    emit("SCROLL", int(arg_str))
                except ValueError:
                    emit("SCROLL", 60)
            elif cmd2 == "@V":
                emit("SETY", int(arg_str or 0), bares[0])
            elif cmd2 == "@R":
                emit("CLR")
            elif cmd2 == "@r":
                # Flush accumulated text lines after a page beat in engine
                emit("PAGE", int(arg_str or 1200), bares[0])
            elif cmd2 == "@s":
                emit("SPEED", int(arg_str or 70), bares[0])
            elif cmd2 == "@c":
                emit("ALPHA", int(arg_str or 0))
            elif cmd2 == "@a":
                # Original @a slot, script, sprite -> spawn real staff01.anm VM card.
                try:
                    slot_n = int(arg_str) if arg_str != "" else 0
                except ValueError:
                    slot_n = 0
                sc_n = bares[0] if len(bares) >= 1 else 0
                sp_n = bares[1] if len(bares) >= 2 else 0
                emit("VM_A", ((slot_n & 0xFF) << 16) | (sp_n & 0xFFFF), sc_n)
            elif cmd2 == "@F":
                target_base = arg_str.rsplit("/", 1)[-1]
                emit("CHAIN", _end_index_for_name(target_base))
            else:
                emit("WAIT", 30)
        emit("END")
        index_table.append((start_idx, len(all_cmds) - start_idx))

    header = struct.pack("<II", 0x31444E45, len(index_table))
    tbl = b"".join(struct.pack("<II", s0, c0) for s0, c0 in index_table)
    end_blob = header + tbl + b"".join(all_cmds)
    return end_blob, endcg_blobs, extra_chars


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("archive", type=Path)
    parser.add_argument("--out", type=Path,
                        default=Path("components/danmaku/assets/game_pack.bin"))
    parser.add_argument("--font", default="/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf")
    parser.add_argument("--full", action="store_true",
                        help="include the ANM enemy/boss sprite sheets + scripts "
                             "(~3.6 MB; meant for /sdcard/th08/game_pack.bin)")
    parser.add_argument("--no-anm", action="store_true",
                        help="skip the ANM sheets even in --full mode")
    args = parser.parse_args()

    archive = Archive(args.archive)
    pack = Pack()

    etama = Anm(archive, "etama.anm")
    player = Anm(archive, "player00.anm")
    enemy = Anm(archive, "enemy.anm")
    boss = Anm(archive, "stg1enm.anm")
    boss2 = Anm(archive, "stg2enm.anm")
    front = Anm(archive, "front.anm")
    stage_bg = Anm(archive, "stg1bg.anm")

    # --- bullets -----------------------------------------------------------
    # 16 colour variants for the <=16px templates (ECL sprite + colour index),
    # 8 variants for the 32px spheres, 6 for the 30px kunai.
    for i in range(16):
        pack.add(f"b8_{i}", etama.sprite(i))
        pack.add(f"b16_{i}", etama.sprite(16 + i))
        pack.add(f"br_{i}", etama.sprite(32 + i))
        pack.add(f"bo_{i}", etama.sprite(48 + i))
        pack.add(f"bd_{i}", etama.sprite(64 + i))
        pack.add(f"be_{i}", etama.sprite(80 + i))
        pack.add(f"bf_{i}", etama.sprite(96 + i))
        pack.add(f"bs_{i}", etama.sprite(152 + i))
    for i in range(8):
        pack.add(f"bg_{i}", etama.sprite(112 + i))
        pack.add(f"bh_{i}", etama.sprite(120 + i))
        pack.add(f"bi_{i}", etama.sprite(128 + i))
    for i in range(6):
        pack.add(f"bk_{i}", etama.sprite(146 + i))

    # --- player ------------------------------------------------------------
    for i, index in enumerate((3, 4, 5, 6)):
        pack.add(f"pl{i}", player.sprite(index))

    # --- fairies -----------------------------------------------------------
    for base, palette in ((0, "fairy_blue"), (32, "fairy_red"), (60, "fairy_yel")):
        for i in range(8):
            pack.add(f"{palette}{i}", enemy.sprite(base + i))

    # --- stage 1 / stage 2 bosses -----------------------------------------
    for i in range(9):
        pack.add(f"boss{i}", boss.sprite(i))
    for i in range(12):
        pack.add(f"boss2_{i}", boss2.sprite(i))

    # --- items / effects ---------------------------------------------------
    for name, index in (("item_point", 117), ("item_power", 118),
                        ("item_big", 119)):
        image = enemy.sprite(index).resize((16, 16), Image.LANCZOS)
        pack.add(name, image)
    pack.add("eff_magic", enemy.sprite(68))
    for i in range(4):
        pack.add(f"eff_ring{i}", enemy.sprite(120 + i).resize((24, 24), Image.LANCZOS))

    # --- title logo --------------------------------------------------------
    logo = front.sprite(0)
    logo = logo.resize((logo.width, logo.height), Image.LANCZOS)
    pack.add("logo", logo)

    # --- backgrounds -------------------------------------------------------
    def stage_background(anm: Anm, gain: float) -> Image.Image:
        image = anm.sprite(0).resize((460, 460), Image.LANCZOS)
        r, g, b, _a = image.split()
        r = r.point(lambda v: int(v * 0.62 * gain))
        g = g.point(lambda v: int(v * 0.55 * gain))
        b = b.point(lambda v: int(v * 0.72 * gain))
        # Always opaque: the background is copied row-wise without alpha, so
        # storing a per-pixel mask would only waste ~210 KB each.
        alpha = Image.new("L", (460, 460), 255)
        return Image.merge("RGBA", (r, g, b, alpha))

    pack.add("bg", stage_background(stage_bg, 1.0))
    try:
        stage_bg2 = Anm(archive, "stg2bg.anm")
        pack.add("bg2", stage_background(stage_bg2, 1.8))
    except Exception as exc:  # noqa: BLE001
        print(f"stage2 background skipped: {exc}")

    # --- ANM enemy/boss animation sheets (full / SD pack only) -------------
    if args.full and not args.no_anm:
        anm_entries_before = len(pack.entries)
        for key, name in ANM_KEYS:
            if name not in archive.entries:
                print(f"anm missing in archive: {name}")
                continue
            try:
                added = add_anm_pack(pack, archive, key, name,
                                     scale=0.8 if key.startswith("t") else 1.0)
            except Exception as exc:  # noqa: BLE001 - keep lean pack usable
                print(f"anm skipped {name}: {exc}")
                continue
            print(f"anm {key}: {name} entries={added}")
        print(f"anm total entries={len(pack.entries) - anm_entries_before}")

    if args.full and not args.no_anm:
        face_before = len(pack.entries)
        for key, name in FACE_KEYS:
            if name not in archive.entries:
                print(f"face missing in archive: {name}")
                continue
            try:
                add_face_pack(pack, archive, key, name)
            except Exception as exc:  # noqa: BLE001
                print(f"face skipped {name}: {exc}")
                continue
        print(f"face total entries={len(pack.entries) - face_before}")

    # --- sound effects -----------------------------------------------------
    lean_sfx = {
        "se_tan00", "se_tan01", "se_damage00", "se_damage01", "se_enep00",
        "se_enep01", "se_item00", "se_pldead00", "se_kira00", "se_graze",
        "se_cat00", "se_cardget", "se_powerup", "se_select00", "se_ok00",
        "se_cancel00", "se_timeout", "se_timeout2", "se_extend", "se_power0",
        "se_nep00", "se_plst00",
    }
    se_count = 0
    se_bytes = 0
    for aname in sorted(n for n in archive.entries if n.startswith("se_") and n.endswith(".wav")):
        stem = aname[:-4]
        if not args.full and stem not in lean_sfx:
            continue
        try:
            pcm = to_mono_22050_s16le(archive.read(aname), 22050)
            pack.add_blob(stem, pcm)
            se_count += 1
            se_bytes += len(pcm)
        except Exception as exc:  # noqa: BLE001
            print(f"sfx skipped {aname}: {exc}")
    print(f"logical se_* (22050 mono s16le): {se_count} blobs, {se_bytes} bytes")

    # --- original ECL scripts (raw, byte-offset format) -------------------
    ecl_names = (
        "ecldata1", "ecldata2", "ecldata3", "ecldata4a", "ecldata4b",
        "ecldata5", "ecldata6", "ecldata7", "ecldata8",
        "ecldata1sp", "ecldata2sp", "ecldata3sp", "ecldata4asp",
        "ecldata4bsp", "ecldata5sp", "ecldata6sp", "ecldata7sp",
        "ecldata8sp", "ecldata_al", "ecldata_rm", "ecldata_sk",
        "ecldata_ym", "ecldata_yy", "ecldata_yk",
    )
    ecl_total = 0
    for stem in ecl_names:
        name = stem + ".ecl"
        if name not in archive.entries:
            print(f"ecl missing in archive: {name}")
            continue
        data = archive.read(name)
        pack.add_blob(f"ecl_{stem}", data)
        ecl_total += len(data)
    print(f"ecl raw: {len(ecl_names)} files, {ecl_total} bytes")

    # --- player shot definitions (.sht) -----------------------------------
    for stem in ("ply00a", "ply00as", "ply01a", "ply01as", "ply02a",
                 "ply02as", "ply03a", "ply03as"):
        name = stem + ".sht"
        if name in archive.entries:
            pack.add_blob("sht_" + stem, archive.read(name))
        else:
            print(f"sht missing in archive: {name}")

    # --- spell cards + dialogue + CJK glyphs --------------------------------
    all_chars: set[str] = set()
    try:
        spell_blob, spell_chars = build_spell_table(archive)
        pack.add_blob("spell_table", spell_blob)
        all_chars |= set(spell_chars)
        print(f"spell table: {len(spell_blob)} bytes, {len(spell_chars)} glyphs")
    except Exception as exc:  # noqa: BLE001
        print(f"spell table skipped: {exc}")
    try:
        dlg_blobs, dlg_chars = build_dialogues(archive)
        for name, blob in dlg_blobs:
            pack.add_blob(name, blob)
        all_chars |= dlg_chars
        print(f"dialogues: {len(dlg_blobs)} files, {len(dlg_chars)} glyphs")
    except Exception as exc:  # noqa: BLE001
        print(f"dialogues skipped: {exc}")
    if args.full:
        try:
            for bname, bdata in build_route_backgrounds(archive):
                pack.add_blob(bname, bdata)
            print("route backgrounds bgr_0..8 packed")
        except Exception as exc:  # noqa: BLE001
            import traceback; traceback.print_exc()
            print(f"route backgrounds skipped: {exc}")
        try:
            end_blob, endcg_blobs, end_chars = build_endings(archive)
            pack.add_blob("end_data", end_blob)
            staff_spn = add_staff_pack(pack, archive)
            print(f"staff_anm packed ({staff_spn} sprites)")
            for ename, edata in sorted(endcg_blobs.items()):
                pack.add_blob(ename, edata)
            all_chars |= end_chars
            print(f"endings: end_data={len(end_blob)}B, images={len(endcg_blobs)}")
        except Exception as exc:  # noqa: BLE001
            import traceback; traceback.print_exc()
            print(f"endings skipped: {exc}")
    if all_chars:
        cjk_blob = bake_cjk_glyphs("".join(sorted(all_chars)))
        pack.add_blob("cjk_font", cjk_blob)
        print(f"cjk font: {len(cjk_blob)} bytes, {len(all_chars)} glyphs")

    # --- font --------------------------------------------------------------
    font_block = bake_font(args.font, 8, 14, 12)
    bgm_block = parse_bgm_table(archive, "thbgm.fmt")
    pack_bytes = bytearray(pack.build())
    # Append font block and patch its offset into the header.
    while len(pack_bytes) % ALIGN:
        pack_bytes += b"\0"
    font_offset = len(pack_bytes)
    pack_bytes += font_block
    while len(pack_bytes) % ALIGN:
        pack_bytes += b"\0"
    bgm_offset = len(pack_bytes)
    pack_bytes += bgm_block
    struct.pack_into("<I", pack_bytes, 12, font_offset)
    struct.pack_into("<I", pack_bytes, 16, bgm_offset)
    struct.pack_into("<I", pack_bytes, 8, len(pack_bytes))

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(pack_bytes)
    print(f"pack: {args.out} entries={len(pack.entries)} bytes={len(pack_bytes)} "
          f"font={len(font_block)}")


if __name__ == "__main__":
    main()
