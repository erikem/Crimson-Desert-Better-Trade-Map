"""Locate verified trade marker controls without supplying object addresses."""

import argparse
from collections import deque
import ctypes as ct
from ctypes import wintypes as wt
import logging
import struct

import probe_runtime as runtime
from probe_discovery import read_store_knowledge
from probe_event_buy import NativePriceData


GAME_SYSTEMS_RVA = 0x73F0CC8
WIDGET_VTABLE_RVA = 0x6347DD0


STAGE_TABLE_RVA = 0x73F3E08
FIXED_STAGE_POSITION_MODE = 5


def trade_marker_identities(native, knowledge):
    stores_by_character = {row["character_ordinal"]: row["store_ordinal"] for row in knowledge}
    if len(stores_by_character) != len(knowledge):
        raise RuntimeError("TRADE_MARKER_CHARACTER_LINKS_AMBIGUOUS")
    identities = {}
    for stage, record in native.static_rows(STAGE_TABLE_RVA):
        x, y, z, mode, metadata = native.unpack(record + 0x40, "3f4xB7xQ")
        if not metadata:
            continue
        character, = native.unpack(metadata + 0x78, "H")
        if character not in stores_by_character:
            continue
        store = stores_by_character[character]
        if mode != FIXED_STAGE_POSITION_MODE or store in identities:
            raise RuntimeError(f"TRADE_MARKER_STAGE_UNVERIFIED store={store} stage={stage} mode={mode}")
        identities[store] = stage, (x, y, z)
    if missing := set(stores_by_character.values()) - identities.keys():
        raise RuntimeError(f"TRADE_MARKER_STAGE_MISSING stores={sorted(missing)}")
    return identities


def scan_trade_marker_objects(native, regions, budget, markers_by_store):
    requested = sum(high - low for low, high in regions)
    if not 0 < requested <= budget:
        raise RuntimeError(f"TRADE_MARKER_SCAN_RANGE_OUTSIDE_BUDGET bytes={requested} budget={budget}")

    map_tag = struct.pack("<Q", native.image_base + runtime.VTABLE_RVAS["world_map"])
    icon_tag = struct.pack("<Q", native.image_base + runtime.VTABLE_RVAS["world_map_icon"])
    store_by_identity = {identity: store for store, identity in markers_by_store.items()}
    maps = {}
    markers = []
    scanned = 0
    block = ct.create_string_buffer(2 * runtime.MIB)
    for low, high in regions:
        for start_of_block in range(low, high, len(block)):
            length = min(high - start_of_block, len(block))
            data = runtime.read_memory(native.reader, native.handle, start_of_block, block, length)
            scanned += len(data)
            for address in aligned_matches(data, start_of_block, map_tag):
                maps[address] = ("world_map", map_tag)
            for address in aligned_matches(data, start_of_block, icon_tag):
                key, second_key, subtype, x, y, z = native.unpack(address + 0xC8, "I12xI2xH3f")
                if key != second_key:
                    continue
                identity = key, (x, y, z)
                if identity not in store_by_identity:
                    continue
                store = store_by_identity[identity]
                owner, = native.unpack(address + 0x110, "Q")
                markers.append((store, owner, {
                    "address": hex(address),
                    "key": key,
                    "xyz": identity[1],
                    "subtype": subtype,
                    "suppressed": any(native.unpack(address + 0x1E0, "3B")),
                }))
    return scanned, requested, maps, markers


def markers_for_root(root, candidates):
    markers = {}
    for store, owner, marker in candidates:
        if owner != root:
            continue
        if store in markers:
            raise RuntimeError(f"TRADE_MARKER_AMBIGUOUS store={store} key={marker['key']}")
        markers[store] = marker
    return markers


def locate_trade_markers(native, intervals, budget, markers_by_store):
    private = list(runtime.private_regions(native.handle))
    regions = [
        (max(start, base), min(end, base + size))
        for start, end in intervals
        for base, size in private
        if base < end and start < base + size
    ]
    scanned, requested, maps, candidates = scan_trade_marker_objects(native, regions, budget, markers_by_store)
    if scanned != requested:
        raise RuntimeError(f"TRADE_MARKER_SCAN_INCOMPLETE bytes={scanned} expected={requested}")
    roots = [
        (address, frames[0])
        for address, candidate in maps.items()
        if (frames := runtime.sample_geometry(native.handle, {address: candidate}))
    ]
    if len(roots) != 1:
        raise RuntimeError(f"TRADE_MARKER_WORLD_MAP_AMBIGUOUS roots={roots}")
    root, frame = roots[0]
    return scanned, (root, frame), markers_for_root(root, candidates)


def widget_vector(native, array, count, capacity):
    if count > capacity:
        raise RuntimeError(f"TRADE_MAP_WIDGET_COUNT_INVALID count={count} capacity={capacity}")
    return native.unpack(array, f"{count}Q") if count else ()


def active_map_scene(native):
    systems, = native.unpack(native.image_base + GAME_SYSTEMS_RVA, "Q")
    if not systems:
        return None
    manager, = native.unpack(systems + 0x10, "Q")
    if not manager:
        return None
    scenes, = native.unpack(manager + 0xB8, "Q")
    if not scenes:
        return None
    widget_type = native.image_base + WIDGET_VTABLE_RVA
    map_type = native.image_base + runtime.VTABLE_RVAS["world_map"]
    roots = []
    for scene in widget_vector(native, *native.unpack(scenes, "QII")):
        if not scene:
            continue
        native.require_vtable(scene, WIDGET_VTABLE_RVA)
        for widget in widget_vector(native, *native.unpack(scene + 0x40, "QII")):
            kind, parent, script = native.unpack(widget, "Q48xQ160xQ")
            if kind != widget_type or parent != scene:
                raise RuntimeError(f"TRADE_MAP_SCENE_CHILD_INVALID widget={widget:#x}")
            if script and native.unpack(script, "Q") == (map_type,):
                if native.unpack(script + 8, "Q") != (widget,):
                    raise RuntimeError(f"TRADE_MAP_CONTROLLER_OWNER_INVALID widget={widget:#x}")
                roots.append((scene, widget, script))
    if len(roots) > 1:
        raise RuntimeError(f"TRADE_MARKER_ACTIVE_MAP_UNVERIFIED roots={len(roots)}")
    return roots[0] if roots else None


def locate_active_trade_markers(native, markers_by_store, progress):
    active_scene = active_map_scene(native)
    if active_scene is None:
        raise RuntimeError("TRADE_MARKER_ACTIVE_MAP_UNAVAILABLE")
    scene, widget, root = active_scene
    widget_type = native.image_base + WIDGET_VTABLE_RVA
    icon_type = native.image_base + runtime.VTABLE_RVAS["world_map_icon"]
    identities = {identity: store for store, identity in markers_by_store.items()}
    markers = {}
    visited = set()
    pending = deque([(widget, scene)])
    while pending:
        address, parent = pending.popleft()
        kind, actual_parent, array, count, capacity, script = native.unpack(address, "Q48xQQII144xQ")
        if address in visited or kind != widget_type or actual_parent != parent:
            raise RuntimeError(f"TRADE_MAP_WIDGET_INVALID widget={address:#x}")
        visited.add(address)
        pending.extend((child, address) for child in widget_vector(native, array, count, capacity))
        if not script or native.unpack(script, "Q") != (icon_type,):
            continue
        key, duplicate, _, x, y, z = native.unpack(script + 0xC8, "I12xI2xH3f")
        identity = key, (x, y, z)
        if key != duplicate or identity not in identities:
            continue
        store = identities[identity]
        if store in markers or native.unpack(script + 8, "Q") != (address,) or native.unpack(script + 0x110, "Q") != (root,):
            raise RuntimeError(f"TRADE_MARKER_OWNER_INVALID store={store} address={script:#x}")
        markers[store] = script
        if progress is not None:
            progress(len(markers), len(identities))
    if markers.keys() != markers_by_store.keys():
        # The game can publish the scene before attaching its trade widgets.
        if not markers or native.unpack(root + 0xAF8, "f") == (0.0,):
            return None
        raise RuntimeError(f"TRADE_MARKER_COVERAGE_INCOMPLETE stores={sorted(markers_by_store.keys() - markers.keys())}")
    return len(visited), root, markers


def aligned_matches(data, base, tag):
    offset = data.find(tag)
    while offset != -1:
        address = base + offset
        if address % 8 == 0:
            yield address
        offset = data.find(tag, offset + 1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--start", type=lambda value: int(value, 0), required=True)
    parser.add_argument("--end", type=lambda value: int(value, 0), required=True)
    parser.add_argument("--budget-mib", type=int, required=True)
    parser.add_argument("--store-ordinal", type=int, action="append", required=True)
    args = parser.parse_args()
    if ct.sizeof(ct.c_void_p) != 8:
        parser.error("64-bit Windows Python is required")
    if not (0 <= args.start < args.end and args.start % 8 == 0 and args.pid > 0 and args.budget_mib > 0):
        parser.error("PID and budget must be positive and the scan range must have an aligned start below its end")
    logging.basicConfig(level=logging.DEBUG)

    open_process = runtime.win32_function("kernel32", "OpenProcess", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD)
    close_handle = runtime.win32_function("kernel32", "CloseHandle", wt.BOOL, wt.HANDLE)
    handle = open_process(runtime.PROCESS_QUERY_INFORMATION | runtime.PROCESS_VM_READ, False, args.pid)
    if not handle:
        raise ct.WinError(ct.get_last_error())
    try:
        _, base = runtime.identify_image(handle)
        native = NativePriceData(handle, base)
        knowledge = read_store_knowledge(native, args.store_ordinal)
        scanned, (map_address, frame), markers = locate_trade_markers(
            native, [(args.start, args.end)], args.budget_mib * runtime.MIB, trade_marker_identities(native, knowledge)
        )
        if knowledge != read_store_knowledge(native, args.store_ordinal):
            raise RuntimeError("TRADE_MARKER_KNOWLEDGE_CHANGED_DURING_SCAN")
        for row in knowledge:
            store = row["store_ordinal"]
            if row["knowledge_level"] and store not in markers:
                raise RuntimeError(f"TRADE_MARKER_DISCOVERED_STORE_MISSING store={store}")
            row["marker"] = markers.get(store)
        runtime.emit("trade_marker_controls", pid=args.pid, sha256=runtime.IMAGE_SHA256,
                     scanned_bytes=scanned, map_address=hex(map_address), map=frame, stores=knowledge)
    finally:
        close_handle(handle)


if __name__ == "__main__":
    main()
