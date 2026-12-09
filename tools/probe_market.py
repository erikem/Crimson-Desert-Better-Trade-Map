"""Read typed market records in a bounded range of the verified game process."""

import argparse
import ctypes as ct
import logging
import re
import struct
import sys
from ctypes import wintypes as wt

import probe_runtime as runtime


STORE_ITEM_VTABLE_RVA = 0x5EE0A88
MARKET_COMPONENT_VTABLE_RVA = 0x5B64028
STOCK_DATA_VTABLE_RVA = 0x6070970
STORE_ITEM_SIZE = 0x68
STOCK_DATA_SIZE = 0x68
STOCK_ITEM_RECORD_SIZE = 0x88


def indexed_nodes(native, index_address):
    divisor, count, buckets, entries = native.unpack(index_address, "II8xQQ")
    nodes = {}
    for slot in range(divisor):
        bucket = buckets + slot * 0x100
        size, = native.unpack(bucket, "I")
        if size > 31:
            raise RuntimeError(f"MARKET_INDEX_BUCKET_SIZE_INVALID bucket={bucket:#x} size={size}")
        pairs = native.unpack(bucket + 8, f"{2 * size}I") if size else ()
        for key, index in zip(pairs[::2], pairs[1::2]):
            if key % divisor != slot or index >= count or key in nodes:
                raise RuntimeError(f"MARKET_INDEX_ENTRY_INVALID key={key} index={index} count={count}")
            nodes[key], = native.unpack(entries + index * 8, "Q")
    return nodes


def live_market_addresses(native, store_keys, quotes_by_store):
    components = native.player_components()
    market, = native.unpack(components + 0xD0, "Q")
    native.require_vtable(market, MARKET_COMPONENT_VTABLE_RVA)
    stores = indexed_nodes(native, market + 0x28)
    records = {}
    for store, quotes in quotes_by_store.items():
        key = store_keys[store]
        node = stores[key]
        if native.unpack(node + 4, "H") != (key,):
            raise RuntimeError(f"MARKET_STORE_KEY_INVALID store={store} node={node:#x}")
        owner = node + 8
        native.require_vtable(owner, runtime.VTABLE_RVAS["store_data"])
        if native.unpack(owner + 8, "H") != (store,):
            raise RuntimeError(f"MARKET_STORE_ORDINAL_INVALID store={store} owner={owner:#x}")
        selected = {}
        for item_key, item_node in indexed_nodes(native, owner + 0x18).items():
            if native.unpack(item_node + 4, "I") != (item_key,):
                raise RuntimeError(f"MARKET_ITEM_KEY_INVALID store={store} node={item_node:#x}")
            address = item_node + 8
            native.require_vtable(address, STORE_ITEM_VTABLE_RVA)
            stock, = native.unpack(address + 8, "Q")
            native.require_vtable(stock, STOCK_DATA_VTABLE_RVA)
            reference, = native.unpack(stock + 0x38, "Q")
            item, = native.unpack(reference + 0x50, "H")
            sell, buy = native.unpack(stock + 0x35, "BB")
            for direction, enabled in (("BUY", buy), ("SELL", sell)):
                quote = item, direction
                if not enabled or quote not in quotes:
                    continue
                if quote in selected:
                    raise RuntimeError(f"MARKET_ITEM_DUPLICATE store={store} item={item} direction={direction}")
                selected[quote] = address
        if missing := quotes - selected.keys():
            raise RuntimeError(f"MARKET_ITEM_RECORDS_MISSING store={store} items={sorted(missing)}")
        records.update({(store, item, direction): (address,) for (item, direction), address in selected.items()})
    return records


def scan_market(handle, image_base, start, end, budget, items_by_store):
    reader = runtime.memory_reader()
    block = ct.create_string_buffer(2 * runtime.MIB)
    object_buffer = ct.create_string_buffer(STOCK_ITEM_RECORD_SIZE)
    store_item_tag = struct.pack("<Q", image_base + STORE_ITEM_VTABLE_RVA)
    store_item_matches = re.compile(re.escape(store_item_tag))
    stock_data_tag = struct.pack("<Q", image_base + STOCK_DATA_VTABLE_RVA)
    regions = [
        (max(base, start), min(base + size, end))
        for base, size in runtime.private_regions(handle)
        if base < end and base + size > start
    ]
    requested = sum(end - start for start, end in regions)
    if not 0 < requested <= budget:
        raise RuntimeError(f"MARKET_SCAN_RANGE_OUTSIDE_BUDGET bytes={requested} budget={budget}")

    rows = {}
    scanned = 0
    for start, end in regions:
        for address in range(start, end, len(block)):
            size = min(len(block), end - address)
            data = runtime.read_memory(reader, handle, address, block, size)
            scanned += len(data)
            for match in store_item_matches.finditer(data):
                candidate = address + match.start()
                if candidate % 8:
                    continue
                raw = runtime.read_memory(reader, handle, candidate, object_buffer, STORE_ITEM_SIZE)
                if len(raw) != STORE_ITEM_SIZE or raw[:8] != store_item_tag:
                    continue
                stock_pointer, = struct.unpack_from("<Q", raw, 0x08)
                stock = runtime.read_memory(reader, handle, stock_pointer, object_buffer, STOCK_DATA_SIZE)
                if len(stock) != STOCK_DATA_SIZE or stock[:8] != stock_data_tag:
                    continue
                store_ordinal, = struct.unpack_from("<H", stock, 0x08)
                if store_ordinal not in items_by_store:
                    continue
                record_pointer, = struct.unpack_from("<Q", stock, 0x38)
                record = runtime.read_memory(
                    reader, handle, record_pointer, object_buffer, STOCK_ITEM_RECORD_SIZE
                )
                if len(record) != STOCK_ITEM_RECORD_SIZE:
                    continue
                item_ordinal, = struct.unpack_from("<I", record, 0x50)
                if item_ordinal not in items_by_store[store_ordinal]:
                    continue
                price_field, = struct.unpack_from("<Q", raw, 0x18)
                sell_field, = struct.unpack_from("<Q", raw, 0x20)
                quantity_field, = struct.unpack_from("<Q", raw, 0x30)
                first_stock, second_stock = struct.unpack_from("<II", stock, 0x20)
                logging.debug(
                    "Market row bytes store=%d item=%d store_item=%s stock_data=%s stock_item_record=%s",
                    store_ordinal, item_ordinal, raw.hex(), stock.hex(), record.hex(),
                )
                rows[candidate] = (store_ordinal, item_ordinal, price_field, sell_field,
                                   quantity_field, first_stock, second_stock)

    requested_keys = {(store, item) for store, items in items_by_store.items() for item in items}
    missing = requested_keys - {row[:2] for row in rows.values()}
    if missing:
        raise RuntimeError(f"MARKET_ITEM_RECORDS_MISSING store_items={sorted(missing)}")
    return scanned, rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--start", type=lambda value: int(value, 0), required=True)
    parser.add_argument("--end", type=lambda value: int(value, 0), required=True)
    parser.add_argument("--budget-mib", type=int, default=4096)
    parser.add_argument("--store-ordinal", type=int, required=True)
    parser.add_argument("--item-ordinal", type=int, action="append", required=True)
    parser.add_argument("--debug", action="store_true")
    args = parser.parse_args()
    if ct.sizeof(ct.c_void_p) != 8 or sys.platform != "win32":
        parser.error("64-bit Windows Python is required")
    if not (0 <= args.start < args.end and args.start % 8 == 0 and args.pid > 0 and args.budget_mib > 0):
        parser.error("PID and budget must be positive and the scan range must have an aligned start below its end")
    if not 0 <= args.store_ordinal <= 0xFFFF or any(not 0 <= ordinal <= 0xFFFFFFFF for ordinal in args.item_ordinal):
        parser.error("Store and item ordinals must fit their native integer widths")
    logging.basicConfig(level=logging.DEBUG if args.debug else logging.WARNING)

    open_process = runtime.win32_function("kernel32", "OpenProcess", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD)
    close_handle = runtime.win32_function("kernel32", "CloseHandle", wt.BOOL, wt.HANDLE)
    handle = open_process(runtime.PROCESS_QUERY_INFORMATION | runtime.PROCESS_VM_READ, False, args.pid)
    if not handle:
        raise ct.WinError(ct.get_last_error())
    try:
        image, image_base = runtime.identify_image(handle)
        runtime.emit("image", pid=args.pid, path=str(image), sha256=runtime.IMAGE_SHA256)
        scanned, records = scan_market(
            handle, image_base, args.start, args.end, args.budget_mib * runtime.MIB,
            {args.store_ordinal: set(args.item_ordinal)},
        )
        rows = sorted({(item, buy, quantity, first, second)
                       for _, item, buy, _, quantity, first, second in records.values()})
        runtime.emit(
            "market_records",
            scanned_bytes=scanned,
            store_ordinal=args.store_ordinal,
            rows=[
                {
                    "item_ordinal": ordinal, "price_field": price,
                    "quantity_field": quantity, "stock_fields": [first_stock, second_stock],
                }
                for ordinal, price, quantity, first_stock, second_stock in rows
            ],
        )
    finally:
        close_handle(handle)


if __name__ == "__main__":
    main()
