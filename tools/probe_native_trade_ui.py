"""Inspect the live native trade panel using widget IDs from the mounted layout."""

import argparse
import ctypes as ct
from ctypes import wintypes as wt
import json

from probe_event_buy import NativePriceData
import probe_runtime as runtime
from probe_trade_markers import active_map_scene, widget_vector, WIDGET_VTABLE_RVA


PANEL_ID = "BtmNativePanel"
STORE_TABLE_RVA = 0x73FA568
ITEM_TABLE_RVA = 0x73F2158
STOCK_DATA_VTABLE_RVA = 0x6070970


def read_trade_catalog(pid):
    open_process = runtime.win32_function("kernel32", "OpenProcess", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD)
    close_handle = runtime.win32_function("kernel32", "CloseHandle", wt.BOOL, wt.HANDLE)
    handle = open_process(runtime.PROCESS_QUERY_INFORMATION | runtime.PROCESS_VM_READ, False, pid)
    if not handle:
        raise ct.WinError(ct.get_last_error())
    try:
        _, base = runtime.identify_image(handle)
        native = NativePriceData(handle, base)
        items = dict(native.static_rows(ITEM_TABLE_RVA))
        goods = {}
        stores = {}
        for store_ordinal, store in native.static_rows(STORE_TABLE_RVA):
            if native.unpack(store + 0x0E, "B") != (1,):
                continue
            stock, count = native.unpack(store + 0x50, "QI")
            offers = set()
            for index in range(count):
                row = stock + index * 0x68
                native.require_vtable(row, STOCK_DATA_VTABLE_RVA)
                sell, buy, ref = native.unpack(row + 0x35, "BBxQ")
                ordinal, = native.unpack(ref + 0x50, "H")
                item, = native.unpack(items[ordinal], "I")
                sides = goods.setdefault(item, set())
                if buy:
                    sides.add("Buy")
                    offers.add((item, "Buy"))
                if sell:
                    sides.add("Sell")
                    offers.add((item, "Sell"))
            if offers:
                stores[store_ordinal] = offers
        return {item: sides for item, sides in goods.items() if sides}, stores
    finally:
        close_handle(handle)


def widget_id(native, widget):
    name, = native.unpack(widget + 0x108, "Q")
    if not name:
        return ""
    raw, = native.unpack(name, "96s")
    return raw.split(b"\0", 1)[0].decode("utf-8")


def widget_tree(native, root):
    pending = [root]
    visited = set()
    while pending:
        widget = pending.pop()
        if widget in visited:
            raise RuntimeError(f"Duplicate native UI widget at {widget:#x}")
        visited.add(widget)
        native.require_vtable(widget, WIDGET_VTABLE_RVA)
        yield widget_id(native, widget), widget
        for child in widget_vector(native, *native.unpack(widget + 0x40, "QII")):
            if native.unpack(child + 0x38, "Q") != (widget,):
                raise RuntimeError(f"Invalid native UI parent for {child:#x}")
            pending.append(child)


def inspect_panel(native):
    active = active_map_scene(native)
    if not active:
        raise RuntimeError("The ordinary world map has no loaded widget tree")
    panel, = (widget for name, widget in widget_tree(native, active[1]) if name == PANEL_ID)
    controls = {name: widget for name, widget in widget_tree(native, panel) if name}
    parts = ("Panel", "Header", "Search", "Clear", "Resize", "Track", "Rows")
    bounds = {part: native.unpack(controls[f"BtmNative{part}"] + 0x70, "4f") for part in parts}
    filters = {
        name: native.unpack(widget + 0x70, "4f")
        for name, widget in controls.items()
        if name.startswith("BtmNativeFilter_") and not name.endswith("_Indicator")
    }
    scripts = [
        name for name, widget in controls.items()
        if native.unpack(widget + 0xE0, "Q") != (0,)
    ]
    if scripts:
        raise RuntimeError(f"Unexpected controller on passive native trade UI widgets: {scripts}")
    drawn = {name: rect for name, rect in filters.items() if rect[2] > 0 and rect[3] > 0}
    return {
        "map_open": native.unpack(active[2] + 0xB35, "B") == (1,),
        "bounds": bounds,
        "row_count": sum(name.startswith("BtmNativeRow_") for name in controls),
        "filter_count": len(filters),
        "drawn_filter_count": len(drawn),
        "first_drawn_filter": next(iter(drawn.items()), None),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pid", type=int, required=True)
    args = parser.parse_args()
    open_process = runtime.win32_function("kernel32", "OpenProcess", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD)
    close_handle = runtime.win32_function("kernel32", "CloseHandle", wt.BOOL, wt.HANDLE)
    handle = open_process(runtime.PROCESS_QUERY_INFORMATION | runtime.PROCESS_VM_READ, False, args.pid)
    if not handle:
        raise ct.WinError(ct.get_last_error())
    try:
        _, base = runtime.identify_image(handle)
        print(json.dumps(inspect_panel(NativePriceData(handle, base))))
    finally:
        close_handle(handle)


if __name__ == "__main__":
    main()
