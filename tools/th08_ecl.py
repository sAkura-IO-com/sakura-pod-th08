#!/usr/bin/env python3
"""TH08 ECL inspection / compilation helper.

Parses the original stage scripts (ecldata*.ecl) so they can be studied and
converted into the engine's compact native stage format.  This file intentionally
stays dependency-free (struct + pathlib only).

Usage:
    python tools/th08_ecl.py list th08.dat
    python tools/th08_ecl.py hist th08.dat ecldata1.ecl
    python tools/th08_ecl.py timeline th08.dat ecldata1.ecl
    python tools/th08_ecl.py dump th08.dat ecldata1.ecl 123
    python tools/th08_ecl.py sub th08.dat ecldata1.ecl 0 40
"""
from __future__ import annotations

import argparse
import collections
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from th08_light_assets import Archive  # noqa: E402

HEADER = 72


class Insn:
    __slots__ = ("time", "opcode", "size", "reserved", "difficulties",
                 "variable_mask", "args", "offset")

    def __init__(self, data: bytes, offset: int):
        (self.time, self.opcode, self.size, self.reserved, self.difficulties,
         self.variable_mask) = struct.unpack_from("<ihhBBH", data, offset)
        self.offset = offset
        self.args = []
        if self.size >= 16:
            self.args = list(struct.unpack_from(
                "<%dI" % ((self.size - 12) // 4), data, offset + 12))

    def __repr__(self) -> str:
        return (f"[{self.offset:04x}] t={self.time:6d} op={self.opcode:4d} "
                f"size={self.size:3d} mask={self.variable_mask:04x} "
                f"args={[hex(a) for a in self.args]}")


class TimelineInsn:
    __slots__ = ("time", "opcode", "size", "difficulties", "args", "offset")

    def __init__(self, data: bytes, offset: int):
        self.time, self.opcode, self.size, self.difficulties = \
            struct.unpack_from("<iHBB", data, offset)
        self.offset = offset
        self.args = []
        if self.size >= 12:
            self.args = list(struct.unpack_from(
                "<%dI" % ((self.size - 8) // 4), data, offset + 8))

    def __repr__(self) -> str:
        return (f"[{self.offset:04x}] t={self.time:6d} op={self.opcode:4d} "
                f"size={self.size:3d} args={[hex(a) for a in self.args]}")


class Ecl:
    def __init__(self, data: bytes):
        self.data = data
        (version, self.sub_count, self.timeline_count) = struct.unpack_from(
            "<Ihh", data, 0)
        if version != 0x800:
            raise ValueError(f"unexpected ECL version {version:#x}")
        self.timeline_offsets = list(struct.unpack_from(
            "<16I", data, 8))
        self.sub_offsets = list(struct.unpack_from(
            "<%dI" % self.sub_count, data, HEADER)) if self.sub_count else []
        self.subs: list[list[Insn]] = []
        for i in range(self.sub_count):
            start = self.sub_offsets[i]
            end = (self.sub_offsets[i + 1] if i + 1 < self.sub_count
                   else self.timeline_offsets[0])
            insns = []
            cursor = start
            while cursor < end:
                insn = Insn(data, cursor)
                insns.append(insn)
                cursor += insn.size
                if insn.opcode == -1:
                    break
            self.subs.append(insns)
        self.timelines: list[list[TimelineInsn]] = []
        for i in range(self.timeline_count):
            start = self.timeline_offsets[i]
            end = self.timeline_offsets[i + 1]
            insns = []
            cursor = start
            while cursor < end:
                insn = TimelineInsn(data, cursor)
                insns.append(insn)
                cursor += insn.size
                if insn.time < 0:
                    break
            self.timelines.append(insns)

    def label(self, offset: int) -> str:
        """Map a byte offset to a sub/instruction address."""
        for i, insns in enumerate(self.subs):
            for insn in insns:
                if insn.offset == offset:
                    return f"sub{i}+{insn.offset - insns[0].offset:04x}(t{insn.time})"
        return f"{offset:#x}"


def load(archive_path: Path, name: str) -> Ecl:
    archive = Archive(archive_path)
    return Ecl(archive.read(name))


# ---------------------------------------------------------------------------
# Compiler: emit the engine's compact stage blob
# ---------------------------------------------------------------------------

STAGE_MAGIC = 0x314C4345  # "ECL1"
JUMP_OPS = {4, 5}
COND_JUMP_OPS = set(range(40, 52))


def compile_stage(ecl: Ecl, stage_index: int = 1) -> tuple[bytes, list[str]]:
    """Flatten the ECL into fixed-size instruction records with resolved jumps."""
    notes: list[str] = []
    flat: list[Insn] = []
    sub_start: list[int] = []
    for insns in ecl.subs:
        sub_start.append(len(flat))
        flat.extend(insns)
    offset_to_index = {insn.offset: index for index, insn in enumerate(flat)}

    insn_bytes = bytearray()
    for index, insn in enumerate(flat):
        args = list(insn.args) + [0] * (8 - len(insn.args))
        if len(insn.args) > 8:
            notes.append(f"op {insn.opcode} has {len(insn.args)} args (truncated)")
            args = args[:8]
        if insn.opcode in JUMP_OPS or insn.opcode in COND_JUMP_OPS:
            rel_index = 1 if insn.opcode in JUMP_OPS else 3
            relative = struct.unpack("<i", struct.pack("<I", insn.args[rel_index]))[0]
            target_offset = insn.offset + relative
            target = offset_to_index.get(target_offset)
            if target is None:
                notes.append(f"unresolved jump at {insn.offset:#x} -> {target_offset:#x}")
                target = index + 1
            args[rel_index] = target & 0xFFFFFFFF
        insn_bytes += struct.pack("<iHBBHH", insn.time, insn.opcode & 0xFFFF,
                                  insn.difficulties, len(insn.args) & 0xFF,
                                  insn.variable_mask & 0xFFFF, 0)
        insn_bytes += struct.pack("<8I", *[a & 0xFFFFFFFF for a in args])

    timeline_flat: list[TimelineInsn] = []
    timeline_start: list[int] = []
    for insns in ecl.timelines:
        timeline_start.append(len(timeline_flat))
        timeline_flat.extend(insns)
    timeline_start.append(len(timeline_flat))
    tl_bytes = bytearray()
    for insn in timeline_flat:
        args = list(insn.args) + [0] * (6 - len(insn.args))
        if len(insn.args) > 6:
            notes.append(f"timeline op {insn.opcode} has {len(insn.args)} args")
            args = args[:6]
        tl_bytes += struct.pack("<iHBB", insn.time, insn.opcode & 0xFFFF,
                                insn.difficulties, len(insn.args) & 0xFF)
        tl_bytes += struct.pack("<6I", *[a & 0xFFFFFFFF for a in args])

    header = bytearray()
    header += struct.pack("<8I", STAGE_MAGIC, 1, len(ecl.subs), len(flat),
                          len(ecl.timelines), len(timeline_flat), stage_index, 0)
    for start, insns in zip(sub_start, ecl.subs):
        header += struct.pack("<II", start, len(insns))
    timeline_header = struct.pack("<%dI" % len(timeline_start), *timeline_start)
    return (bytes(header) + bytes(insn_bytes) + timeline_header + bytes(tl_bytes),
            notes)


def disassemble(ecl: Ecl) -> str:
    lines = []
    for i, insns in enumerate(ecl.subs):
        lines.append(f";; sub {i} ({len(insns)} instructions)")
        for insn in insns:
            lines.append(str(insn))
    for i, insns in enumerate(ecl.timelines):
        lines.append(f";; timeline {i} ({len(insns)} instructions)")
        for insn in insns:
            lines.append(str(insn))
    return "\n".join(lines)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("command", choices=["list", "hist", "timeline", "sub",
                                            "dump", "sums", "compile",
                                            "disasm"])
    parser.add_argument("archive", type=Path)
    parser.add_argument("ecl", nargs="?")
    parser.add_argument("args", nargs="*")
    ns = parser.parse_args()

    if ns.command == "list":
        archive = Archive(ns.archive)
        for name in sorted(archive.entries):
            if name.endswith(".ecl"):
                print(name, archive.entries[name][1])
        return

    ecl = load(ns.archive, ns.ecl)

    if ns.command == "compile":
        blob, notes = compile_stage(ecl)
        out = Path(ns.args[0]) if ns.args else Path("/tmp/ecl_stage1.bin")
        out.write_bytes(blob)
        for note in notes:
            print("note:", note)
        print(f"compiled {ns.ecl}: {len(blob)} bytes -> {out}")
        return

    if ns.command == "disasm":
        print(disassemble(ecl))
        return

    if ns.command == "sums":
        print(f"subs={ecl.sub_count} timelines={ecl.timeline_count}")
        total = sum(len(s) for s in ecl.subs)
        print(f"instructions={total}")
        sizes = sorted(((sum(i.size for i in s), i) for i, s in enumerate(ecl.subs)),
                       reverse=True)
        print("largest subs:", [(t, n) for t, n in sizes[:10]])
        return

    if ns.command == "hist":
        hist = collections.Counter()
        for insns in ecl.subs:
            for insn in insns:
                hist[insn.opcode] += 1
        for opcode, count in hist.most_common():
            print(f"op {opcode:4d}: {count}")
        print("--- timeline opcodes ---")
        thist = collections.Counter()
        for insns in ecl.timelines:
            for insn in insns:
                thist[insn.opcode] += 1
        for opcode, count in thist.most_common():
            print(f"top {opcode:4d}: {count}")
        return

    if ns.command == "timeline":
        index = int(ns.args[0]) if ns.args else 0
        for insn in ecl.timelines[index]:
            print(insn)
        return

    if ns.command == "sub":
        index = int(ns.args[0])
        limit = int(ns.args[1]) if len(ns.args) > 1 else 10 ** 9
        for insn in ecl.subs[index][:limit]:
            print(insn)
        return

    if ns.command == "dump":
        index = int(ns.args[0])
        for insn in ecl.subs[index]:
            print(insn)
        return


if __name__ == "__main__":
    main()
