"""Show the player-selected BUY and SELL prices on the world map."""

import argparse
from contextlib import ExitStack
import ctypes as ct
from ctypes import wintypes as wt
import logging
from pathlib import Path
import sys
import time

import probe_runtime as runtime
from probe_assets import read_item_names, read_trade_icons
from probe_discovery import active_knowledge_levels, read_store_knowledge
from probe_event_buy import ITEM_TABLE_RVA, NativePriceData, STORE_TABLE_RVA
from probe_market import STOCK_DATA_SIZE, STOCK_DATA_VTABLE_RVA
from probe_trade_markers import active_map_scene, locate_active_trade_markers, trade_marker_identities
from prototype_demeniss import COPPER_CURRENCY, OverlayWindow, game_client, game_window, map_frame, map_viewport, marker_anchor
from quote_bridge import CAPACITY, QuoteBridge
from trade_filter_panel import TradeFilterPanel


LABEL_WIDTH = 640
ROW_HEIGHT = 29
# Keep each request within the native map thread's per-batch timeout.
QUOTE_BATCH_SIZE = min(CAPACITY, 128)
VK_F12 = 0x7B
GAME_WINDOW_CLASS = "WindowsLauncherClassName"
GAME_WINDOW_TITLE = "Crimson Desert"
SYNCHRONIZE = 0x00100000
WAIT_OBJECT_0 = 0
WAIT_TIMEOUT = 258


def trade_knowledge(native):
    stores = [
        ordinal for ordinal, row in native.static_rows(STORE_TABLE_RVA)
        if native.unpack(row + 0x0E, "B") == (1,)
    ]
    return read_store_knowledge(native, stores)


def trade_catalog(native, item_names):
    stock_by_store = {}
    names = {}
    available_sides = {}
    for store, row in native.static_rows(STORE_TABLE_RVA):
        if native.unpack(row + 0x0E, "B") != (1,):
            continue
        entries, count = native.unpack(row + 0x50, "QI")
        stock_by_store[store] = []
        for index in range(count):
            stock = entries + index * STOCK_DATA_SIZE
            native.require_vtable(stock, STOCK_DATA_VTABLE_RVA)
            sell, buy, reference = native.unpack(stock + 0x35, "BB1xQ")
            item, = native.unpack(reference + 0x50, "H")
            if not (buy or sell):
                continue
            if item not in names:
                item_id, = native.unpack(native.static_row(ITEM_TABLE_RVA, item), "I")
                if item_id not in item_names:
                    raise RuntimeError(f"TRADE_ITEM_NAME_MISSING item={item} item_id={item_id}")
                names[item] = (item_id, item_names[item_id])
                available_sides[item] = set()
            for side, enabled in ((1, buy), (0, sell)):
                if enabled:
                    available_sides[item].add(side)
                    stock_by_store[store].append((item, index, side))
    catalog = {item: (name, available_sides[item]) for item, (_, name) in names.items()}
    return catalog, stock_by_store, {item: item_id for item, (item_id, _) in names.items()}


def select_quotes(identities, catalog, stock_by_store, selection):
    return {
        store: [
            ((store, item, stage, index, side), catalog[item][0])
            for item, index, side in stock_by_store[store] if (item, side) in selection
        ]
        for store, (stage, _) in identities.items()
    }


def fetch_quotes(bridge, requests, player, level_table, active):
    results = []
    for start in range(0, len(requests), QUOTE_BATCH_SIZE):
        response = bridge.quotes(requests[start:start + QUOTE_BATCH_SIZE], player, level_table[0], active)
        if response is None:
            return None
        results.extend(response)
    return dict(zip(requests, results, strict=True))


def format_quotes(selections, results):
    requested = [pick for picks in selections.values() for pick in picks]
    quotes = {store: [] for store in selections}
    unresolved = {store: [] for store in selections}
    territories = {}
    for key, name in requested:
        if key not in results:
            continue
        store, item, _, _, side = key
        result = results[key]
        direction = "BUY" if side else "SELL"
        if result is None:
            unresolved[store].append((direction, item))
            continue
        currency, territory, amount = result
        if currency != COPPER_CURRENCY or amount <= 0:
            raise RuntimeError(f"TRADE_NATIVE_QUOTE_INVALID store={store} item={item} currency={currency} amount={amount}")
        if territories.setdefault(store, territory) != territory:
            raise RuntimeError(f"TRADE_NATIVE_TERRITORY_CHANGED store={store}")
        quotes[store].append(f"{name}  {direction}  {amount} copper")
    if requested and len(requested) == len(results) and not any(quotes.values()):
        raise RuntimeError(f"TRADE_NATIVE_NO_QUOTES count={len(requested)}")
    return {store: tuple(lines) for store, lines in quotes.items()}, unresolved, territories


def map_is_open(native, map_address):
    scale, = native.unpack(map_address + 0xAF8, "f")
    flag, = native.unpack(map_address + runtime.WORLD_MAP_OPEN_OFFSET, "B")
    if flag not in (0, 1):
        raise RuntimeError(f"WORLD_MAP_OPEN_FLAG_INVALID address={map_address:#x} value={flag}")
    return bool(flag) and scale > 0.0


def bind_map(native, status):
    level_table = active_knowledge_levels(native)
    knowledge = trade_knowledge(native)
    recognized = [row for row in knowledge if row["knowledge_level"]]
    identities = trade_marker_identities(native, recognized)
    binding = locate_active_trade_markers(
        native, identities, status.progress if status is not None else None
    )
    if binding is None:
        return None
    widgets, map_address, icon_addresses = binding
    return level_table, knowledge, identities, widgets, map_address, icon_addresses


def discovery_matches(native, level_table, knowledge):
    levels, _ = level_table
    return all(native.unpack(levels + row["knowledge_ordinal"] * 0x18, "I") == (row["knowledge_level"],)
               for row in knowledge)


class ScanStatus:
    def __init__(self, overlay, window, foreground, get_rect, to_screen, panel):
        self.overlay = overlay
        self.window = window
        self.foreground = foreground
        self.panel = panel
        self.get_rect = get_rect
        self.to_screen = to_screen
        self.next_update = 0
        self.enabled = True
        self.was_focused = False
        self.was_pressed = False
        self.key_state = runtime.win32_function("user32", "GetAsyncKeyState", ct.c_short, ct.c_int)

    def poll_toggle(self):
        foreground = self.foreground()
        focused = foreground == self.window or self.panel.has_focus(foreground)
        pressed = focused and bool(self.key_state(VK_F12) & 0x8000)
        changed = focused and self.was_focused and pressed and not self.was_pressed
        self.was_focused = focused
        self.was_pressed = pressed
        if changed:
            self.enabled = not self.enabled
            runtime.emit("trade_map_batch_toggle", enabled=self.enabled, key="F12")
        return focused, changed and self.enabled

    def show(self, *lines):
        bounds = None
        if self.foreground() == self.window:
            (viewport_width, _), (x, y) = game_client(self.window, self.get_rect, self.to_screen)
            width, height = self.overlay.size
            bounds = (x + viewport_width - width - 48, y + 112, width, height)
        self.overlay.paint(bounds, lines)
        self.overlay.pump()

    def progress(self, attempted, total):
        now = time.monotonic()
        if now >= self.next_update or attempted == total:
            self.show("Trade Markers", f"Loading… {100 * attempted // total}%")
            self.next_update = now + 0.25

    def hide(self):
        self.overlay.paint(None, None)

    def show_error(self, error):
        code = str(error).split(maxsplit=1)[0] if str(error) else type(error).__name__
        while self.overlay.font.getlength(code) > self.overlay.size[0] - 16:
            code = code[:-2].rstrip("…") + "…"
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            self.show("Trade Markers — Error", code)
            time.sleep(0.1)


def run(pid, window, native, get_rect, to_screen, status, session_open, catalog, stock_by_store, selection):
    started = time.perf_counter()
    binding = bind_map(native, status)
    if binding is None:
        if status is None:
            raise RuntimeError("TRADE_MAP_MARKERS_PENDING")
        status.hide()
        return
    level_table, knowledge, identities, widgets, map_address, icon_addresses = binding
    player = native.active_player()
    if player is None or not map_is_open(native, map_address):
        if status is None:
            raise RuntimeError("TRADE_NATIVE_MAP_NOT_OPEN")
        status.hide()
        return

    def context_active():
        return (session_open() and native.active_player() == player and
                active_knowledge_levels(native) == level_table and map_is_open(native, map_address))

    def announce(result):
        quotes, unresolved, territories = result
        runtime.emit("trade_map_batch_ready", stores=quotes, unresolved=unresolved, marker_widgets=widgets,
                     territories=territories, bind_seconds=time.perf_counter() - started)

    with ExitStack() as resources:
        selections = select_quotes(identities, catalog, stock_by_store, selection)
        requests = tuple(key for picks in selections.values() for key, _ in picks)
        if status is None:
            with ExitStack() as check_resources:
                bridge = QuoteBridge(pid) if requests else None
                if bridge is not None:
                    check_resources.callback(bridge.close)
                received = fetch_quotes(bridge, requests, player, level_table, context_active)
            if received is None or not context_active() or not discovery_matches(native, level_table, knowledge):
                raise RuntimeError("TRADE_NATIVE_QUOTE_CONTEXT_CHANGED")
            announce(format_quotes(selections, received))
            return

        bridge = None
        overlays = {}
        last_paint = {}
        current = None
        dirty = True
        results = {}
        next_refresh = next_discovery = time.monotonic() + 1
        status.hide()

        def quote_active():
            status.panel.pump()
            focused, _ = status.poll_toggle()
            return (focused and status.enabled and not status.panel.interacting
                    and status.panel.selection() == selection and context_active())

        def paint(quotes, viewport, origin):
            frame = map_frame(native, map_address) if any(quotes.values()) else None
            ui_bounds = map_viewport(native, map_address) if frame and frame["is_open"] else None
            for store, lines in quotes.items():
                bounds = None
                if ui_bounds and lines:
                    anchor = marker_anchor(native, icon_addresses[store], identities[store], frame, ui_bounds, viewport)
                    if anchor is not None:
                        left, middle = anchor
                        height = 12 + ROW_HEIGHT * len(lines)
                        top = max(0, min(middle - height // 2, viewport[1] - height))
                        if left + LABEL_WIDTH > viewport[0]:
                            left = max(0, left - LABEL_WIDTH - 44)
                        if height <= viewport[1]:
                            bounds = (origin[0] + left, origin[1] + top, LABEL_WIDTH, height)
                new_paint = (bounds, lines if bounds else None)
                if new_paint == last_paint.get(store, (None, None)):
                    continue
                previous = None
                if bounds and (store not in overlays or overlays[store].size != bounds[2:]):
                    previous = overlays.get(store)
                    overlays[store] = OverlayWindow(bounds[2:])
                try:
                    overlays[store].paint(*new_paint)
                finally:
                    if previous is not None:
                        previous.close()
                if bool(bounds) != bool(last_paint.get(store, (None, None))[0]):
                    runtime.emit("trade_map_batch_visibility", store=store, visible=bool(bounds), bounds=bounds)
                last_paint[store] = new_paint

        def close_overlays():
            for overlay in overlays.values():
                overlay.close()

        resources.callback(close_overlays)
        inactive_since = None
        require_rebind = False
        while session_open():
            status.panel.pump()
            focused, resumed = status.poll_toggle()
            require_rebind |= not status.enabled
            if resumed or (status.enabled and require_rebind):
                return
            now = time.monotonic()
            if not (status.enabled and focused):
                if inactive_since is None:
                    inactive_since = now
                if not status.enabled or now - inactive_since >= 0.08:
                    if status.enabled:
                        status.panel.park()
                    else:
                        status.panel.hide()
                    if last_paint:
                        paint(dict.fromkeys(last_paint, ()), None, None)
                time.sleep(0.01)
                continue
            if inactive_since is not None and next_refresh <= now:
                # Let the game present the restored frame before requesting periodic quotes.
                next_refresh = now + 0.10
            inactive_since = None
            if status.panel.interacting:
                status.panel.wait_for_input(8)
                continue
            if not context_active():
                return
            if now >= next_discovery:
                if not discovery_matches(native, level_table, knowledge):
                    return
                next_discovery = now + 1

            viewport, origin = game_client(window, get_rect, to_screen)
            status.panel.show(origin)
            selected = status.panel.selection()
            if selected != selection:
                selection = selected
                selections = select_quotes(identities, catalog, stock_by_store, selection)
                requests = tuple(key for picks in selections.values() for key, _ in picks)
                results = {key: results[key] for key in requests if key in results}
                dirty = True
            if dirty:
                result = format_quotes(selections, results)
                if current is None:
                    announce(result)
                elif current != result:
                    quotes, unresolved, territories = result
                    runtime.emit("trade_map_batch_prices_changed", stores=quotes, unresolved=unresolved,
                                 territories=territories)
                current = result
                dirty = False
            paint(current[0], viewport, origin)

            missing = tuple(key for key in requests if key not in results)
            pending = missing or (requests if now >= next_refresh else ())
            if pending:
                if bridge is None:
                    bridge = QuoteBridge(pid)
                    resources.callback(bridge.close)
                received = fetch_quotes(bridge, pending, player, level_table, quote_active)
                if received is not None and context_active():
                    results.update(received)
                    dirty = True
                    if not missing or len(missing) == len(requests):
                        next_refresh = time.monotonic() + 1
                    continue
            status.panel.wait_for_input(25)


def watch_game(check, cdmw, check_selection):
    win = runtime.win32_function
    find_window = win("user32", "FindWindowW", wt.HWND, wt.LPCWSTR, wt.LPCWSTR)
    owner = win("user32", "GetWindowThreadProcessId", wt.DWORD, wt.HWND, ct.POINTER(wt.DWORD))
    open_process = win("kernel32", "OpenProcess", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD)
    close = win("kernel32", "CloseHandle", wt.BOOL, wt.HANDLE)
    wait = win("kernel32", "WaitForSingleObject", wt.DWORD, wt.HANDLE, wt.DWORD)
    item_names = {}
    while True:
        window = find_window(GAME_WINDOW_CLASS, GAME_WINDOW_TITLE)
        pid = wt.DWORD()
        if not window or not owner(window, ct.byref(pid)):
            if check:
                raise RuntimeError("TRADE_MAP_GAME_WINDOW_UNAVAILABLE")
            time.sleep(0.25)
            continue
        handle = open_process(runtime.PROCESS_QUERY_INFORMATION | runtime.PROCESS_VM_READ | SYNCHRONIZE,
                              False, pid.value)
        if not handle:
            raise ct.WinError(ct.get_last_error())

        def session_open():
            state = wait(handle, 0)
            if state == WAIT_OBJECT_0:
                return False
            if state != WAIT_TIMEOUT:
                raise ct.WinError(ct.get_last_error())
            current_pid = wt.DWORD()
            return bool(owner(window, ct.byref(current_pid))) and current_pid.value == pid.value

        try:
            image, base = runtime.identify_image(handle)
            game = image.parent.parent
            if game not in item_names:
                item_names[game] = read_item_names(game, cdmw)
            native = NativePriceData(handle, base)
            foreground, get_rect, to_screen = game_window(window, pid.value)
            catalog, stock_by_store, item_ids = trade_catalog(native, item_names[game])
            if check:
                available = {(item, side) for item, (_, sides) in catalog.items() for side in sides}
                if missing := check_selection - available:
                    raise RuntimeError(f"TRADE_FILTER_CHECK_SELECTION_INVALID items={sorted(missing)}")
                run(pid.value, window, native, get_rect, to_screen, None, session_open,
                    catalog, stock_by_store, check_selection)
                return

            runtime.emit("trade_map_game_attached", pid=pid.value, window=window)
            with ExitStack() as resources:
                overlay = OverlayWindow((520, 72))
                resources.callback(overlay.close)
                panel = TradeFilterPanel(catalog, read_trade_icons(game, item_ids), window)
                resources.callback(panel.close)
                runtime.emit("trade_filter_panel_ready", catalog_size=len(catalog))
                status = ScanStatus(overlay, window, foreground, get_rect, to_screen, panel)
                while session_open():
                    try:
                        panel.pump()
                        focused, _ = status.poll_toggle()
                        if status.enabled and focused and native.active_player() is not None:
                            scene = active_map_scene(native)
                            if scene is not None and map_is_open(native, scene[2]):
                                _, origin = game_client(window, get_rect, to_screen)
                                panel.show(origin)
                                run(pid.value, window, native, get_rect, to_screen, status, session_open,
                                    catalog, stock_by_store, panel.selection())
                                continue
                        panel.hide()
                        time.sleep(0.05)
                    except Exception as error:
                        if not session_open():
                            logging.debug("Game closed during overlay work", exc_info=True)
                            break
                        if native.active_player() is None or active_map_scene(native) is None:
                            logging.debug("Game save or map scene unavailable during overlay work", exc_info=True)
                            status.hide()
                            time.sleep(0.05)
                            continue
                        panel.hide()
                        logging.exception("Trade map stopped")
                        status.show_error(error)
                        raise SystemExit(1) from error
            runtime.emit("trade_map_game_detached", pid=pid.value, window=window)
        finally:
            close(handle)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--cdmw", type=Path, required=True, help="CDMW-Full source checkout")
    parser.add_argument("--buy", type=int, action="append", default=[], metavar="ITEM_ORDINAL")
    parser.add_argument("--sell", type=int, action="append", default=[], metavar="ITEM_ORDINAL")
    args = parser.parse_args()
    if (args.buy or args.sell) and not args.check:
        parser.error("--buy and --sell are used with --check")
    if sys.platform != "win32" or ct.sizeof(ct.c_void_p) != 8:
        parser.error("64-bit Windows Python is required")
    selection = {(item, 1) for item in args.buy} | {(item, 0) for item in args.sell}
    watch_game(args.check, args.cdmw, selection)


if __name__ == "__main__":
    main()
