"""Check that every HIP device image in a binary was compiled for the target its bundle entry names.

    python verify_hip_targets.py BINARY [--expect gfx1100,gfx11-generic,...]

Scans an executable, object or archive for clang offload bundles. Each AMD entry carries a target label
(hipv4-amdgcn-amd-amdhsa--gfx1102) and an ELF code object whose e_flags record the processor it was
compiled for. A label/code mismatch means a GPU of that family receives another family's machine code.

Also checks the scratch size of every kernel: each has one entry and nothing at run time chooses another, so each must be
safe by itself (fixed, and no multiple of 4 KB a wave).
"""
import argparse
import struct
import sys

BUNDLE_MAGIC = b"__CLANG_OFFLOAD_BUNDLE__"
COMPRESSED_MAGIC = b"CCOB"
EM_AMDGPU = 224
EF_AMDGPU_MACH = 0x0FF
MACH_BY_TARGET = {
    "gfx1100": 0x041,
    "gfx1101": 0x046,
    "gfx10-1-generic": 0x052,
    "gfx10-3-generic": 0x053,
    "gfx11-generic": 0x054,
    "gfx12-generic": 0x059,
    "gfx1201": 0x04E,  # an RX 9070 XT alone: test builds
}
TARGET_BY_MACH = {mach: target for target, mach in MACH_BY_TARGET.items()}


def bundles(data):
    position = 0
    while True:
        start = data.find(BUNDLE_MAGIC, position)
        if start < 0:
            return
        position = start + len(BUNDLE_MAGIC)
        if start + 32 > len(data):
            continue
        count = struct.unpack_from("<Q", data, start + 24)[0]
        if count == 0 or count > 64:
            continue  # the magic string itself, e.g. inside the runtime
        cursor = start + 32
        entries = []
        for _ in range(count):
            offset, size, label_size = struct.unpack_from("<QQQ", data, cursor)
            cursor += 24
            label = data[cursor:cursor + label_size].decode("ascii", "replace")
            cursor += label_size
            entries.append((label, data[start + offset:start + offset + size]))
        yield start, entries


def compiled_mach(image):
    if len(image) < 52 or image[:4] != b"\x7fELF" or image[4] != 2:
        return None
    machine = struct.unpack_from("<H", image, 18)[0]
    if machine != EM_AMDGPU:
        return None
    return struct.unpack_from("<I", image, 48)[0] & EF_AMDGPU_MACH


def unpack(data, at):
    """The MessagePack value at `at` (what code object metadata uses), and where the next one starts."""
    kind = data[at]
    at += 1

    def sized(short, first, widths):
        nonlocal at
        if kind < first:
            return kind & short
        width = widths[kind - first]
        value = int.from_bytes(data[at:at + width], "big")
        at += width
        return value

    if kind < 0x80:
        return kind, at
    if kind < 0x90 or kind in (0xDE, 0xDF):
        table = {}
        for _ in range(sized(0x0F, 0xDE, (2, 4))):
            key, at = unpack(data, at)
            table[key], at = unpack(data, at)
        return table, at
    if kind < 0xA0 or kind in (0xDC, 0xDD):
        items = []
        for _ in range(sized(0x0F, 0xDC, (2, 4))):
            item, at = unpack(data, at)
            items.append(item)
        return items, at
    if kind < 0xC0 or kind in (0xD9, 0xDA, 0xDB):
        size = sized(0x1F, 0xD9, (1, 2, 4))
        return data[at:at + size].decode("utf-8"), at + size
    if kind in (0xC2, 0xC3):
        return kind == 0xC3, at
    if 0xCC <= kind <= 0xCF:
        return sized(0, 0xCC, (1, 2, 4, 8)), at
    raise ValueError(f"unexpected MessagePack type {kind:#x}")


def kernels(image):
    """The kernels' metadata of an AMD code object."""
    table = struct.unpack_from("<Q", image, 32)[0]
    size, count = struct.unpack_from("<HH", image, 54)
    for index in range(count):
        header = table + index * size
        if struct.unpack_from("<I", image, header)[0] != 4:  # PT_NOTE
            continue
        note = struct.unpack_from("<Q", image, header + 8)[0]
        end = note + struct.unpack_from("<Q", image, header + 32)[0]
        while note + 12 <= end:
            name_size, data_size, kind = struct.unpack_from("<III", image, note)
            start = note + 12 + (name_size + 3) // 4 * 4
            if kind == 32:  # NT_AMDGPU_METADATA
                return unpack(image[start:start + data_size], 0)[0].get("amdhsa.kernels", [])
            note = start + (data_size + 3) // 4 * 4
    return []


def scratch_verdict(kernel):
    """'' when a kernel with one entry may run, else why not. A wave's scratch is rounded up to 256 bytes (gfx11, gfx12) or
    1 KB (gfx10): with either, the waves must not lie whole multiples of 4 KB apart."""
    size, wave = kernel.get(".private_segment_fixed_size"), kernel.get(".wavefront_size")
    if kernel.get(".uses_dynamic_stack", False):
        return f"dynamic stack (at least {size} bytes a thread)"
    if size is None or wave not in (32, 64):
        return "scratch or wave size not known"
    for unit in (256, 1024):
        spacing = (size * wave + unit - 1) // unit * unit
        if spacing and spacing % 4096 == 0:
            return f"{size} bytes a thread, {spacing} a wave of {wave}"
    return ""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary")
    parser.add_argument("--expect", default="", help="comma-separated gfx targets every bundle must contain")
    args = parser.parse_args()
    expected = {target for target in args.expect.split(",") if target}
    data = open(args.binary, "rb").read()

    failures = []
    found = 0
    unsafe = {}
    for start, entries in bundles(data):
        labels = set()
        for label, image in entries:
            if "amdgcn" not in label:
                continue
            target = label.rsplit("--", 1)[-1].split(":", 1)[0]
            labels.add(target)
            mach = compiled_mach(image)
            actual = TARGET_BY_MACH.get(mach, "unknown" if mach is None else hex(mach))
            status = "ok" if mach is not None and mach == MACH_BY_TARGET.get(target) else "MISMATCH"
            print(f"bundle@{start:#x} {target}: code object for {actual} ({len(image)} bytes) {status}")
            if status != "ok":
                failures.append(f"bundle@{start:#x} {target} holds {actual} code")
            if mach is not None:
                for kernel in kernels(image):
                    verdict = scratch_verdict(kernel)
                    if verdict:
                        unsafe.setdefault(target, {})[kernel[".name"]] = verdict
        if labels:
            found += 1
            if expected and labels != expected:
                failures.append(f"bundle@{start:#x} targets {sorted(labels)} != {sorted(expected)}")
    if found == 0:
        if COMPRESSED_MAGIC in data:
            failures.append("only compressed offload bundles found; this check needs uncompressed bundles")
        else:
            failures.append("no AMD offload bundles found")
    for target, listed in sorted(unsafe.items()):
        for name, verdict in sorted(listed.items()):
            failures.append(f"{target}: unsafe scratch size: {name[:160]}: {verdict}")
    for failure in failures:
        print("FAIL", failure)
    if not failures:
        print(f"PASS {found} HIP bundle(s): every device image matches its target, every kernel's scratch size is safe")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
