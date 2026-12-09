"""Display verified BUY and SELL quotes for Demeniss and Anvil Hill."""

import argparse
from contextlib import ExitStack
import ctypes as ct
from ctypes import wintypes as wt
import math
import os
from pathlib import Path
import struct
import sys
import time

import probe_runtime as runtime
from probe_discovery import active_knowledge_levels, read_store_knowledge
from probe_event_buy import NativePriceData, RATE_SCALE, multiply_price, read_event_prices
from probe_market import STOCK_DATA_VTABLE_RVA, STORE_ITEM_VTABLE_RVA, scan_market
from probe_trade_markers import locate_trade_markers, trade_marker_identities


DEMENISS_STORE = 124
ANVIL_STORE = 140
ITEM = 3712
PEPPER_ITEM = 3724
CANNON_POWDER_ITEM = 3741
COPPER_CURRENCY = 2086
ANVIL_CAPTURE_EVENT = (56, {1030: -710000, 1033: -520000, 1034: -500000})
WS_EX_LAYERED = 0x00080000
WS_EX_NOACTIVATE = 0x08000000
WS_EX_TOOLWINDOW = 0x00000080
WS_EX_TOPMOST = 0x00000008
WS_EX_TRANSPARENT = 0x00000020
WS_POPUP = 0x80000000
ULW_ALPHA = 0x02
SWP_NOACTIVATE = 0x0010
SWP_SHOWWINDOW = 0x0040
SW_HIDE = 0
HWND_TOPMOST = -1
PM_REMOVE = 1
DEMENISS_LABEL_SIZE = 350, 76
ANVIL_LABEL_SIZE = 390, 76


def position(native, map_address, icon_address, marker_identity, knowledge_ordinal, viewport):
    levels, count = active_knowledge_levels(native)
    if knowledge_ordinal >= count:
        raise RuntimeError("PROTOTYPE_KNOWLEDGE_ROW_MISSING")
    level, = native.unpack(levels + knowledge_ordinal * 0x18, "I")
    frame = map_frame(native, map_address)
    anchor = None
    if frame["is_open"] and level:
        anchor = marker_anchor(native, icon_address, marker_identity, frame, map_viewport(native, map_address),
                               viewport)
    return levels, level, frame, anchor


def map_frame(native, map_address):
    map_rva = runtime.VTABLE_RVAS["world_map"]
    vtable = (native.image_base + map_rva).to_bytes(8, "little")
    frames = runtime.sample_geometry(native.handle, {map_address: ("world_map", vtable)})
    if len(frames) != 1:
        raise RuntimeError("PROTOTYPE_MAP_ADDRESS_INVALID")
    return frames[0]


def map_viewport(native, map_address):
    map_widget, = native.unpack(map_address + 8, "Q")
    bounds = native.unpack(map_widget + 0x70, "4f")
    left, top, right, bottom = bounds
    if not all(map(math.isfinite, bounds)) or not (left < right and top < bottom):
        raise RuntimeError(f"PROTOTYPE_MAP_WIDGET_VIEWPORT_INVALID address={map_widget:#x}")
    return bounds


def marker_anchor(native, icon_address, marker_identity, frame, ui_bounds, viewport):
    width, height = viewport
    key, (x, y, z) = marker_identity
    px = width * (0.5 + (x - frame["center_x"]) / (1920 * frame["scale"]))
    py = height * (0.5 - (z - frame["center_z"]) / (1080 * frame["scale"]))
    if not (0 <= px < width and 0 <= py < height):
        return None
    native.require_vtable(icon_address, runtime.VTABLE_RVAS["world_map_icon"])
    keys = native.unpack(icon_address + 0xC8, "I12xI")
    xyz = native.unpack(icon_address + 0xE0, "3f")
    if keys != (key, key) or (x, y, z) != xyz:
        raise RuntimeError(f"PROTOTYPE_MARKER_ADDRESS_INVALID stage={key}")
    marker, = native.unpack(icon_address + 0xDE, "H")
    if marker != 416 or any(native.unpack(icon_address + 0x1E0, "3B")):
        return None

    widget, = native.unpack(icon_address + 8, "Q")
    left, top, right, bottom = native.unpack(widget + 0xD0, "4f")
    ui_left, ui_top, ui_right, ui_bottom = ui_bounds
    scale_x = width / (ui_right - ui_left)
    scale_y = height / (ui_bottom - ui_top)
    left, right = (left - ui_left) * scale_x, (right - ui_left) * scale_x
    top, bottom = (top - ui_top) * scale_y, (bottom - ui_top) * scale_y
    if (abs((left + right) / 2 - px) >= 2 or abs((top + bottom) / 2 - py) >= 2
            or not left < right or not top < bottom):
        return None
    return round(right + 5), round((top + bottom) / 2)


class OverlayWindow:
    def __init__(self, size):
        from PIL import ImageFont

        win = runtime.win32_function
        create = win("user32", "CreateWindowExW", wt.HWND, wt.DWORD, wt.LPCWSTR, wt.LPCWSTR,
                     wt.DWORD, ct.c_int, ct.c_int, ct.c_int, ct.c_int, wt.HWND, wt.HMENU,
                     wt.HINSTANCE, wt.LPVOID)
        destroy = win("user32", "DestroyWindow", wt.BOOL, wt.HWND)
        self.set_position = win("user32", "SetWindowPos", wt.BOOL, wt.HWND, wt.HWND,
                                ct.c_int, ct.c_int, ct.c_int, ct.c_int, wt.UINT)
        self.show_window = win("user32", "ShowWindow", wt.BOOL, wt.HWND, ct.c_int)
        self.peek = win("user32", "PeekMessageW", wt.BOOL, ct.POINTER(wt.MSG), wt.HWND,
                        wt.UINT, wt.UINT, wt.UINT)
        self.dispatch = win("user32", "DispatchMessageW", ct.c_ssize_t, ct.POINTER(wt.MSG))
        self.update_layer = win("user32", "UpdateLayeredWindow", wt.BOOL, wt.HWND, wt.HDC,
                                ct.POINTER(wt.POINT), ct.POINTER(wt.SIZE), wt.HDC,
                                ct.POINTER(wt.POINT), wt.DWORD, ct.c_void_p, wt.DWORD)
        create_dc = win("gdi32", "CreateCompatibleDC", wt.HDC, wt.HDC)
        delete_dc = win("gdi32", "DeleteDC", wt.BOOL, wt.HDC)
        create_bitmap = win("gdi32", "CreateDIBSection", wt.HBITMAP, wt.HDC, ct.c_void_p,
                            wt.UINT, ct.POINTER(ct.c_void_p), wt.HANDLE, wt.DWORD)
        delete_bitmap = win("gdi32", "DeleteObject", wt.BOOL, wt.HANDLE)
        select = win("gdi32", "SelectObject", wt.HANDLE, wt.HDC, wt.HANDLE)
        self.size = size
        width, height = size
        header = ct.create_string_buffer(struct.pack("<IiiHHIIiiII", 40, width, -height,
                                                     1, 32, 0, 0, 0, 0, 0, 0))
        self.bits = ct.c_void_p()
        self.font = ImageFont.truetype(Path(os.environ["WINDIR"]) / "Fonts" / "segoeuib.ttf", 22)
        with ExitStack() as resources:
            self.dc = create_dc(None)
            if not self.dc:
                raise ct.WinError(ct.get_last_error())
            resources.callback(delete_dc, self.dc)
            bitmap = create_bitmap(self.dc, header, 0, ct.byref(self.bits), None, 0)
            if not bitmap:
                raise ct.WinError(ct.get_last_error())
            resources.callback(delete_bitmap, bitmap)
            previous = select(self.dc, bitmap)
            if not previous:
                raise ct.WinError(ct.get_last_error())
            resources.callback(select, self.dc, previous)
            self.handle = create(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW
                                 | WS_EX_TRANSPARENT | WS_EX_TOPMOST, "STATIC",
                                 "Better Trade Map Prototype", WS_POPUP,
                                 0, 0, width, height, None, None, None, None)
            if not self.handle:
                raise ct.WinError(ct.get_last_error())
            resources.callback(destroy, self.handle)
            self.resources = resources.pop_all()
        self.message = wt.MSG()
        self.lines = None

    def close(self):
        self.resources.close()

    def paint(self, bounds, lines):
        if bounds is None:
            self.show_window(self.handle, SW_HIDE)
            return
        if lines != self.lines:
            from PIL import Image, ImageDraw

            width, height = self.size
            surface = Image.new("RGBA", self.size, (32, 30, 27, 255))
            draw = ImageDraw.Draw(surface)
            draw.rectangle((0, 0, width - 1, height - 1), outline="#d5af63")
            for index, line in enumerate(lines):
                if self.font.getlength(line) > width - 16:
                    raise RuntimeError(f"PROTOTYPE_LABEL_TOO_WIDE text={line!r}")
                y = (2 * index + 1) * height // (2 * len(lines))
                draw.text((width // 2, y), line, fill="#fff2d2", font=self.font, anchor="mm")
            pixels = surface.tobytes("raw", "BGRA")
            ct.memmove(self.bits, pixels, len(pixels))
            x, y, width, height = bounds
            target = wt.POINT(x, y)
            size = wt.SIZE(width, height)
            source = wt.POINT()
            blend = ct.create_string_buffer(bytes((0, 0, 255, 1)))
            if not self.update_layer(self.handle, None, ct.byref(target), ct.byref(size), self.dc,
                                     ct.byref(source), 0, blend, ULW_ALPHA):
                raise ct.WinError(ct.get_last_error())
            self.lines = lines
        if not self.set_position(self.handle, HWND_TOPMOST, *bounds,
                                 SWP_NOACTIVATE | SWP_SHOWWINDOW):
            raise ct.WinError(ct.get_last_error())

    def pump(self):
        while self.peek(ct.byref(self.message), self.handle, 0, 0, PM_REMOVE):
            self.dispatch(ct.byref(self.message))


def game_client(window, get_rect, to_screen):
    bounds = wt.RECT()
    origin = wt.POINT()
    if not get_rect(window, ct.byref(bounds)) or not to_screen(window, ct.byref(origin)):
        raise ct.WinError(ct.get_last_error())
    viewport = bounds.right, bounds.bottom
    if viewport != (3840, 2160):
        raise RuntimeError(f"PROTOTYPE_UNVERIFIED_VIEWPORT size={viewport}")
    return viewport, (origin.x, origin.y)


def market_amounts(native, store, item, addresses):
    quotes = set()
    for address in addresses:
        native.require_vtable(address, STORE_ITEM_VTABLE_RVA)
        stock, buy, sell, quantity = native.unpack(address + 8, "Q8xQQ8xQ")
        native.require_vtable(stock, STOCK_DATA_VTABLE_RVA)
        ordinal, reference = native.unpack(stock + 8, "H46xQ")
        if ordinal != store or native.unpack(reference + 0x50, "I") != (item,):
            raise RuntimeError(f"PROTOTYPE_MARKET_RECORD_INVALID address={address:#x}")
        quotes.add((buy, sell, quantity))
    if len(quotes) != 1:
        raise RuntimeError(f"PROTOTYPE_MARKET_RECORD_DISAGREEMENT store={store} item={item} quotes={quotes}")
    (buy, sell, _), = quotes
    return buy, sell


def quote_lines(native, store, anvil_records):
    if store == DEMENISS_STORE:
        _, _, _, _, quotes = read_event_prices(native, store, [ITEM], "BUY")
        salt, = quotes
        _, _, _, _, quotes = read_event_prices(native, store, [PEPPER_ITEM], "SELL")
        pepper, = quotes
        return (f"Salt  BUY  {salt['unit_price']} copper", f"Black Pepper  SELL  {pepper['unit_price']} copper")

    event = native.event_rates(335)
    if event != ANVIL_CAPTURE_EVENT:
        raise RuntimeError("ANVIL_PROTOTYPE_EVENT_CHANGED")
    _, _, powder_groups = native.item_price_and_groups(CANNON_POWDER_ITEM, COPPER_CURRENCY)
    if any(group in event[1] for group in powder_groups):
        raise RuntimeError("ANVIL_PROTOTYPE_POWDER_EVENT_APPLIES")
    salt, salt_sell = market_amounts(native, store, ITEM, anvil_records[ITEM])
    powder_buy, powder_base = market_amounts(native, store, CANNON_POWDER_ITEM, anvil_records[CANNON_POWDER_ITEM])
    if not salt or salt_sell or powder_buy or not powder_base:
        raise RuntimeError("ANVIL_PROTOTYPE_MARKET_DIRECTION_UNVERIFIED")
    powder = multiply_price(powder_base, RATE_SCALE + native.sell_bonus())
    return (f"Salt  BUY  {salt} copper", f"Cannon Powder  SELL  {powder} copper")


def game_window(window, game_pid):
    win = runtime.win32_function
    dpi = win("user32", "SetProcessDpiAwarenessContext", wt.BOOL, ct.c_void_p)
    current_dpi = win("user32", "GetThreadDpiAwarenessContext", ct.c_void_p)
    same_dpi = win("user32", "AreDpiAwarenessContextsEqual", wt.BOOL, ct.c_void_p, ct.c_void_p)
    owner = win("user32", "GetWindowThreadProcessId", wt.DWORD, wt.HWND, ct.POINTER(wt.DWORD))
    foreground = win("user32", "GetForegroundWindow", wt.HWND)
    get_rect = win("user32", "GetClientRect", wt.BOOL, wt.HWND, ct.POINTER(wt.RECT))
    to_screen = win("user32", "ClientToScreen", wt.BOOL, wt.HWND, ct.POINTER(wt.POINT))
    if not same_dpi(current_dpi(), -4) and not dpi(-4):
        raise ct.WinError(ct.get_last_error())
    pid = wt.DWORD()
    if not owner(window, ct.byref(pid)) or pid.value != game_pid:
        raise RuntimeError("PROTOTYPE_WINDOW_OWNER_MISMATCH")
    return foreground, get_rect, to_screen


def run(args, native):
    foreground, get_rect, to_screen = game_window(args.window, args.pid)
    viewport, _ = game_client(args.window, get_rect, to_screen)
    store = args.store_ordinal
    row, = read_store_knowledge(native, [store])
    knowledge = row["knowledge_ordinal"]
    identities = trade_marker_identities(native, [row])
    _, (map_address, _), markers = locate_trade_markers(
        native, [(args.start, args.end)], args.budget_mib * runtime.MIB, identities
    )
    icon_address = int(markers[store]["address"], 16)
    anvil_records = {}
    if store == ANVIL_STORE:
        _, records = scan_market(
            native.handle, native.image_base, *args.anvil_market_range, args.budget_mib * runtime.MIB,
            {store: {ITEM, CANNON_POWDER_ITEM}},
        )
        for item in (ITEM, CANNON_POWDER_ITEM):
            addresses = tuple(address for address, row in records.items() if row[1] == item)
            if len(addresses) != 2:
                raise RuntimeError(f"ANVIL_PROTOTYPE_EXPECTED_TWO_MARKET_RECORDS item={item} found={len(addresses)}")
            anvil_records[item] = addresses
    levels, level, frame, anchor = position(native, map_address, icon_address, identities[store], knowledge, viewport)
    lines = quote_lines(native, store, anvil_records) if level else None
    runtime.emit("trade_overlay_prototype_ready", store=store, lines=lines, knowledge_level=level,
                 map_open=frame["is_open"], anchor=anchor, viewport=viewport)
    if args.check:
        return

    label_size = DEMENISS_LABEL_SIZE if store == DEMENISS_STORE else ANVIL_LABEL_SIZE
    overlay = OverlayWindow(label_size)
    last_paint = (None, None)
    displayed = False
    next_price = time.monotonic() + 1 if lines is not None else 0
    try:
        while True:
            viewport, (origin_x, origin_y) = game_client(args.window, get_rect, to_screen)
            current_levels, _, _, anchor = position(
                native, map_address, icon_address, identities[store], knowledge, viewport
            )
            bounds = None
            if current_levels != levels:
                overlay.paint(None, None)
                last_paint = (None, None)
                levels = current_levels
                next_price = 0
            if anchor is not None and foreground() == args.window:
                left, center_y = anchor
                width, height = label_size
                if left + width <= viewport[0] and height / 2 <= center_y <= viewport[1] - height / 2:
                    bounds = (origin_x + left, origin_y + center_y - height // 2, width, height)
                if bounds is not None and time.monotonic() >= next_price:
                    lines = quote_lines(native, store, anvil_records)
                    next_price = time.monotonic() + 1
            paint = (bounds, lines if bounds is not None else None)
            if paint != last_paint:
                overlay.paint(*paint)
                last_paint = paint
            if (bounds is not None) != displayed:
                displayed = bounds is not None
                runtime.emit("trade_overlay_prototype_visibility", store=store, visible=displayed,
                             anchor=anchor if displayed else None)
            overlay.pump()
            time.sleep(0.05)
    finally:
        overlay.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pid", type=int, required=True)
    for name in ("window", "start", "end"):
        parser.add_argument(f"--{name}", type=lambda value: int(value, 0), required=True)
    parser.add_argument("--budget-mib", type=int, required=True)
    parser.add_argument("--store-ordinal", type=int, choices=[DEMENISS_STORE, ANVIL_STORE], required=True)
    parser.add_argument("--anvil-market-range", type=lambda value: int(value, 0), nargs=2,
                        metavar=("START", "END"))
    parser.add_argument("--check", action="store_true", help="validate inputs without opening a window")
    args = parser.parse_args()
    if sys.platform != "win32" or ct.sizeof(ct.c_void_p) != 8:
        parser.error("64-bit Windows Python is required")
    if not (0 <= args.start < args.end and args.start % 8 == 0 and args.budget_mib > 0):
        parser.error("The scan range must have an aligned start below its end and a positive budget")
    if args.store_ordinal == ANVIL_STORE:
        if args.anvil_market_range is None:
            parser.error("Anvil Hill requires --anvil-market-range START END")
        market_start, market_end = args.anvil_market_range
        if not 0 <= market_start < market_end or market_start % 8:
            parser.error("The market range must have an aligned start below its end")
    elif args.anvil_market_range is not None:
        parser.error("--anvil-market-range is only valid for Anvil Hill")
    open_process = runtime.win32_function("kernel32", "OpenProcess", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD)
    close = runtime.win32_function("kernel32", "CloseHandle", wt.BOOL, wt.HANDLE)
    handle = open_process(runtime.PROCESS_QUERY_INFORMATION | runtime.PROCESS_VM_READ, False, args.pid)
    if not handle:
        raise ct.WinError(ct.get_last_error())
    try:
        _, base = runtime.identify_image(handle)
        run(args, NativePriceData(handle, base))
    finally:
        close(handle)


if __name__ == "__main__":
    main()
