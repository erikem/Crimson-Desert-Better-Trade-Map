"""Read character-linked trade knowledge from the active save for selected stores."""

import argparse
from collections import defaultdict
import ctypes as ct
from ctypes import wintypes as wt
import sys

import probe_runtime as runtime
from probe_event_buy import NativePriceData, STORE_TABLE_RVA


CHARACTER_TABLE_RVA = 0x73F20F8
NPC_TABLE_RVA = 0x73FA560
KNOWLEDGE_TABLE_RVA = 0x73F2148
KNOWLEDGE_COMPONENT_VTABLE_RVA = 0x5B5E098


def active_knowledge_levels(native):
    components = native.player_components()
    component, = native.unpack(components + 0x150, "Q")
    native.require_vtable(component, KNOWLEDGE_COMPONENT_VTABLE_RVA)
    return native.unpack(component + 0x18, "QI")


def read_store_knowledge(native, store_ordinals):
    requested = set(store_ordinals)
    for ordinal in requested:
        store = native.static_row(STORE_TABLE_RVA, ordinal)
        if native.unpack(store + 0x0E, "B") != (1,):
            raise RuntimeError(f"TRADE_KNOWLEDGE_UNSUPPORTED_STORE store={ordinal}")

    npc_stores = {}
    for ordinal, npc in native.static_rows(NPC_TABLE_RVA):
        store, = native.unpack(npc + 0x12, "H")
        if store in requested:
            npc_stores[ordinal] = store

    trader_stores = {}
    for ordinal, character in native.static_rows(CHARACTER_TABLE_RVA):
        npc, = native.unpack(character + 0xA2, "H")
        if npc in npc_stores:
            trader_stores[ordinal] = npc_stores[npc]

    links = defaultdict(list)
    for ordinal, knowledge in native.static_rows(KNOWLEDGE_TABLE_RVA):
        entries, count = native.unpack(knowledge + 0x38, "QI")
        if not count:
            continue
        characters = native.unpack(entries, f"{count}H")
        for character in characters:
            if character in trader_stores:
                links[trader_stores[character]].append((ordinal, characters))

    levels, count = active_knowledge_levels(native)

    rows = []
    for store in sorted(requested):
        candidates = links[store]
        if len(candidates) != 1 or len(candidates[0][1]) != 1:
            raise RuntimeError(f"TRADE_KNOWLEDGE_LINK_UNVERIFIED store={store} links={candidates}")
        knowledge, (character,) = candidates[0]
        if knowledge >= count:
            raise RuntimeError(f"TRADE_KNOWLEDGE_INDEX_MISSING store={store} knowledge={knowledge}")
        level, = native.unpack(levels + knowledge * 0x18, "I")
        rows.append({
            "store_ordinal": store, "character_ordinal": character,
            "knowledge_ordinal": knowledge, "knowledge_level": level,
        })
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--store-ordinal", type=int, action="append", required=True)
    args = parser.parse_args()
    if sys.platform != "win32" or ct.sizeof(ct.c_void_p) != 8:
        parser.error("64-bit Windows Python is required")
    if args.pid <= 0 or any(not 0 <= store < 0xFFFF for store in args.store_ordinal):
        parser.error("PID must be positive and each store ordinal must be between 0 and 65534")
    open_process = runtime.win32_function("kernel32", "OpenProcess", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD)
    close_handle = runtime.win32_function("kernel32", "CloseHandle", wt.BOOL, wt.HANDLE)
    handle = open_process(runtime.PROCESS_QUERY_INFORMATION | runtime.PROCESS_VM_READ, False, args.pid)
    if not handle:
        raise ct.WinError(ct.get_last_error())
    try:
        image, base = runtime.identify_image(handle)
        rows = read_store_knowledge(NativePriceData(handle, base), args.store_ordinal)
        runtime.emit("trade_knowledge", pid=args.pid, path=str(image), sha256=runtime.IMAGE_SHA256, stores=rows)
    finally:
        close_handle(handle)


if __name__ == "__main__":
    main()
