"""Run a bounded, read-only runtime probe against the verified Windows build."""

import argparse
import ctypes as ct
import hashlib
import json
import logging
import math
import struct
import sys
import time
from ctypes import wintypes as wt
from pathlib import Path


IMAGE_SHA256 = "08d72c2b1a7c938c50ff17b328b7f6719ccf84cefd58c67ae8d0e68676a4f954"
VTABLE_RVAS = {
    "world_map": 0x5C19A20,
    "world_map_observer": 0x5C185E8,
    "world_map_icon": 0x5C1B0F8,
    "observer_phase": 0x5B2FAD0,
    "observer_end_phase": 0x5B2FB18,
    "merchant_buy_ui": 0x5C6CDF0,
    "merchant_sell_ui": 0x5C00A50,
    "store_data": 0x5B64170,
    "store_save_data": 0x5E64220,
    "store_data_save_data": 0x5E63260,
    "store_item_save_data": 0x5E637A0,
    "discovered_object_save_data": 0x5E5E3A0,
}
MAP_GEOMETRY_SIZE = 0xAFC
WORLD_MAP_OPEN_OFFSET = 0xB35
MIB = 1024 * 1024
READABLE_PROTECTIONS = {0x02, 0x04, 0x08, 0x20, 0x40, 0x80}
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
MEM_COMMIT = 0x1000
MEM_PRIVATE = 0x20000
PAGE_GUARD = 0x100
LIST_MODULES_64BIT = 0x02


class MemoryRegion(ct.Structure):
    _fields_ = [
        ("base", ct.c_void_p),
        ("allocation_base", ct.c_void_p),
        ("allocation_protection", wt.DWORD),
        ("partition_id", wt.WORD),
        ("size", ct.c_size_t),
        ("state", wt.DWORD),
        ("protection", wt.DWORD),
        ("type", wt.DWORD),
    ]


def win32_function(dll, name, result, *arguments):
    function = getattr(ct.WinDLL(dll, use_last_error=True), name)
    function.restype = result
    function.argtypes = arguments
    return function


def inspect_process(pid, skip_bytes, budget, seconds):
    open_process = win32_function(
        "kernel32", "OpenProcess", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD
    )
    close_handle = win32_function("kernel32", "CloseHandle", wt.BOOL, wt.HANDLE)
    handle = open_process(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not handle:
        raise ct.WinError(ct.get_last_error())
    try:
        image, base = identify_image(handle)
        emit("image", pid=pid, path=str(image), sha256=IMAGE_SHA256)
        counts, candidates, scanned = locate_objects(handle, base, skip_bytes, budget)
        emit("scan", scanned_bytes=scanned, candidate_counts=counts)
        deadline = time.monotonic() + seconds
        previous = None
        while True:
            frames = sample_geometry(handle, candidates)
            if frames != previous:
                emit("map_geometry_candidates", frames=frames)
                previous = frames
            if time.monotonic() >= deadline:
                break
            time.sleep(0.2)
    finally:
        close_handle(handle)


def identify_image(handle):
    query = win32_function(
        "kernel32", "QueryFullProcessImageNameW", wt.BOOL,
        wt.HANDLE, wt.DWORD, wt.LPWSTR, ct.POINTER(wt.DWORD)
    )
    name = ct.create_unicode_buffer(32768)
    length = wt.DWORD(len(name))
    if not query(handle, 0, name, ct.byref(length)):
        raise ct.WinError(ct.get_last_error())
    image = Path(name.value)
    with image.open("rb") as source:
        digest = hashlib.file_digest(source, "sha256").hexdigest()
    if image.name.lower() != "crimsondesert.exe" or digest != IMAGE_SHA256:
        raise SystemExit(f"UNSUPPORTED_BUILD path={image} sha256={digest}")

    enumerate_modules = win32_function(
        "psapi", "EnumProcessModulesEx", wt.BOOL, wt.HANDLE,
        ct.POINTER(wt.HMODULE), wt.DWORD, ct.POINTER(wt.DWORD), wt.DWORD
    )
    base = wt.HMODULE()
    required = wt.DWORD()
    if not enumerate_modules(
        handle, ct.byref(base), ct.sizeof(base), ct.byref(required), LIST_MODULES_64BIT
    ):
        raise ct.WinError(ct.get_last_error())
    if not base.value:
        raise RuntimeError("NO_IMAGE_BASE")
    return image, base.value


def private_regions(handle):
    query = win32_function(
        "kernel32", "VirtualQueryEx", ct.c_size_t,
        wt.HANDLE, ct.c_void_p, ct.POINTER(MemoryRegion), ct.c_size_t
    )
    address = 0
    region = MemoryRegion()
    while query(handle, address, ct.byref(region), ct.sizeof(region)):
        if (
            region.state == MEM_COMMIT and region.type == MEM_PRIVATE
            and region.protection & 0xFF in READABLE_PROTECTIONS
            and not region.protection & PAGE_GUARD
        ):
            yield region.base, region.size
        address = (region.base or 0) + region.size
    error = ct.get_last_error()
    if error != 87:
        raise ct.WinError(error)


def memory_reader():
    return win32_function(
        "kernel32", "ReadProcessMemory", wt.BOOL, wt.HANDLE, ct.c_void_p,
        ct.c_void_p, ct.c_size_t, ct.POINTER(ct.c_size_t)
    )


def read_memory(reader, handle, address, buffer, size):
    count = ct.c_size_t()
    if not reader(handle, address, buffer, size, ct.byref(count)):
        error = ct.get_last_error()
        if error not in {299, 487, 998}:
            raise ct.WinError(error)
        logging.debug("Page became unreadable at %#x (%d requested): %s",
                      address, size, ct.WinError(error))
    return ct.string_at(buffer, count.value)


def locate_objects(handle, image_base, skip_bytes, budget):
    reader = memory_reader()
    buffer = ct.create_string_buffer(2 * MIB)
    patterns = {struct.pack("<Q", image_base + rva): name for name, rva in VTABLE_RVAS.items()}
    suffix_offset = 3
    suffixes = {pattern[suffix_offset:] for pattern in patterns}
    counts = dict.fromkeys(VTABLE_RVAS, 0)
    map_candidates = {}
    attempted = 0
    scanned = 0
    for base, size in sorted(private_regions(handle), key=lambda region: region[1]):
        if skip_bytes >= size:
            skip_bytes -= size
            continue
        first_offset = skip_bytes
        skip_bytes = 0
        for offset in range(first_offset, size, len(buffer)):
            remaining = budget - attempted
            if remaining == 0:
                return counts, map_candidates, scanned
            length = min(len(buffer), size - offset, remaining)
            data = read_memory(reader, handle, base + offset, buffer, length)
            attempted += length
            scanned += len(data)
            for suffix in suffixes:
                match = data.find(suffix, suffix_offset)
                while match != -1:
                    position = match - suffix_offset
                    if position % 8 == 0:
                        pattern = data[position:position + 8]
                        if pattern in patterns:
                            name = patterns[pattern]
                            counts[name] += 1
                            if name in {"world_map", "world_map_observer"}:
                                map_candidates[base + offset + position] = (name, pattern)
                    match = data.find(suffix, match + 1)
    if attempted == 0:
        raise ValueError("SCAN_INTERVAL_EMPTY")
    return counts, map_candidates, scanned


def sample_geometry(handle, candidates):
    reader = memory_reader()
    buffer = ct.create_string_buffer(WORLD_MAP_OPEN_OFFSET + 1)
    frames = []
    for address, (name, vtable) in candidates.items():
        is_world_map = name == "world_map"
        size = len(buffer) if is_world_map else MAP_GEOMETRY_SIZE
        data = read_memory(reader, handle, address, buffer, size)
        if len(data) != size or data[:8] != vtable:
            continue
        center_x, center_z = struct.unpack_from("<ff", data, 0xAB8)
        reference_width, reference_height = struct.unpack_from("<ff", data, 0xAC8)
        scale, = struct.unpack_from("<f", data, 0xAF8)
        if (reference_width, reference_height) != (1920.0, 1080.0):
            continue
        if not (all(map(math.isfinite, (center_x, center_z, scale))) and scale > 0):
            continue
        frame = {"type": name, "center_x": center_x, "center_z": center_z, "scale": scale}
        if is_world_map:
            open_flag = data[WORLD_MAP_OPEN_OFFSET]
            if open_flag not in (0, 1):
                raise RuntimeError(f"WORLD_MAP_OPEN_FLAG_INVALID address={address:#x} value={open_flag}")
            frame["is_open"] = bool(open_flag)
        frames.append(frame)
    return frames


def emit(event, **fields):
    print(json.dumps({"event": event, "time_unix": time.time(), **fields}, allow_nan=False), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--skip-mib", type=int, default=0, help="skip this many MiB in region-size order")
    parser.add_argument("--budget-mib", type=int, default=1024)
    parser.add_argument("--observe-seconds", type=float, default=0)
    parser.add_argument("--debug", action="store_true")
    args = parser.parse_args()
    if ct.sizeof(ct.c_void_p) != 8 or sys.platform != "win32":
        parser.error("64-bit Windows Python is required")
    if args.pid < 1 or args.budget_mib < 1:
        parser.error("PID and budget must be positive")
    if args.skip_mib < 0 or not math.isfinite(args.observe_seconds) or args.observe_seconds < 0:
        parser.error("Skip distance and observation time must be finite and nonnegative")
    logging.basicConfig(level=logging.DEBUG if args.debug else logging.WARNING)
    inspect_process(args.pid, args.skip_mib * MIB, args.budget_mib * MIB, args.observe_seconds)


if __name__ == "__main__":
    main()
