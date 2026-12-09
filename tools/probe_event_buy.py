"""Reproduce event-adjusted trade prices for a store with a verified map node."""

import argparse
import ctypes as ct
import struct
import sys
from ctypes import wintypes as wt

import probe_runtime as runtime
from probe_market import STOCK_DATA_SIZE, STOCK_DATA_VTABLE_RVA


ITEM_TABLE_RVA = 0x73F2158
STORE_TABLE_RVA = 0x73FA568
EVENT_TABLE_RVA = 0x73F2830
FACTION_NODE_TABLE_RVA = 0x73F3B78
REGION_TABLE_RVA = 0x73F2168
GAME_CONTEXT_RVA = 0x73F0CD0
EVENT_MANAGER_VTABLE_RVA = 0x5B5CCA0
ACTIVE_EVENT_LIST_VTABLE_RVA = 0x5B0F540
RATE_SCALE = 1_000_000
INVALID_ORDINAL = 0xFFFF
TERRITORY_REGION_TYPE = 5
NODE_REGION_TYPE = 7
PLAYER_EFFECTS_VTABLE_RVA = 0x5B63948
DIRECT_EFFECT_TABLE_RVA = 0x73FA570
LEVELED_EFFECT_TABLE_RVA = 0x73F21B0


class NativePriceData:
    def __init__(self, handle, image_base):
        self.handle = handle
        self.image_base = image_base
        self.reader = runtime.memory_reader()

    def unpack(self, address, layout):
        record = struct.Struct("<" + layout)
        buffer = ct.create_string_buffer(record.size)
        data = runtime.read_memory(self.reader, self.handle, address, buffer, record.size)
        if len(data) != record.size:
            raise RuntimeError(f"NATIVE_PRICE_READ_FAILED address={address:#x} bytes={record.size}")
        return record.unpack(data)

    def table_entries(self, table_rva):
        table, = self.unpack(self.image_base + table_rva, "Q")
        return self.unpack(table + 0x18, "QI")

    def static_row(self, table_rva, ordinal):
        entries, count = self.table_entries(table_rva)
        if not 0 <= ordinal < count:
            raise RuntimeError(f"NATIVE_PRICE_ORDINAL_MISSING table={table_rva:#x} ordinal={ordinal}")
        row, = self.unpack(entries + ordinal * 0x30 + 0x20, "Q")
        if not row:
            raise RuntimeError(f"NATIVE_PRICE_ROW_NOT_LOADED table={table_rva:#x} ordinal={ordinal}")
        return row

    def static_rows(self, table_rva):
        entries, count = self.table_entries(table_rva)
        pointers = self.unpack(entries, "32xQ8x" * count)
        for ordinal, row in enumerate(pointers):
            if not row:
                raise RuntimeError(f"NATIVE_PRICE_ROW_NOT_LOADED table={table_rva:#x} ordinal={ordinal}")
            yield ordinal, row

    def region_lineage(self, region_ordinal):
        visited = set()
        while region_ordinal != INVALID_ORDINAL:
            if region_ordinal in visited:
                raise RuntimeError(f"NATIVE_PRICE_REGION_CYCLE region={region_ordinal}")
            visited.add(region_ordinal)
            region = self.static_row(REGION_TABLE_RVA, region_ordinal)
            kind, parent = self.unpack(region + 0x0D, "B6xH")
            yield region_ordinal, kind
            region_ordinal = parent

    def store_region(self, store_ordinal):
        nodes = []
        for node, record in self.static_rows(FACTION_NODE_TABLE_RVA):
            knowledge, store = self.unpack(record + 0x1A, "H6xH")
            if store == store_ordinal:
                nodes.append((node, knowledge))
        if len(nodes) != 1 or nodes[0][1] == INVALID_ORDINAL:
            raise RuntimeError(f"NATIVE_PRICE_STORE_NODE_UNVERIFIED store={store_ordinal} nodes={nodes}")
        node, knowledge = nodes[0]

        regions = []
        for ordinal, record in self.static_rows(REGION_TABLE_RVA):
            kind, region_knowledge = self.unpack(record + 0x0D, "B10xH")
            if kind == NODE_REGION_TYPE and region_knowledge == knowledge:
                regions.append(ordinal)
        if len(regions) != 1:
            raise RuntimeError(f"NATIVE_PRICE_NODE_REGION_UNVERIFIED store={store_ordinal} node={node} regions={regions}")
        node_region = regions[0]
        for region, kind in self.region_lineage(node_region):
            if kind == TERRITORY_REGION_TYPE:
                return node, node_region, region
        raise RuntimeError(f"NATIVE_PRICE_NODE_TERRITORY_UNVERIFIED store={store_ordinal} node_region={node_region}")

    def require_vtable(self, address, rva):
        vtable, = self.unpack(address, "Q")
        if vtable != self.image_base + rva:
            raise RuntimeError(f"NATIVE_PRICE_TYPE_MISMATCH address={address:#x} rva={rva:#x}")

    def trade_event(self):
        context, = self.unpack(self.image_base + GAME_CONTEXT_RVA, "Q")
        manager_slot, = self.unpack(context + 0xC8, "Q")
        manager, = self.unpack(manager_slot, "Q")
        self.require_vtable(manager, EVENT_MANAGER_VTABLE_RVA)
        active, = self.unpack(manager + 0x90, "Q")
        self.require_vtable(active, ACTIVE_EVENT_LIST_VTABLE_RVA)

        count, entries = self.unpack(active + 0x0C, "I16xQ")
        trade_events = []
        event_entries = self.unpack(entries, f"{count}Q") if count else ()
        for entry in event_entries:
            ordinal, = self.unpack(entry + 0x18, "H")
            if ordinal == INVALID_ORDINAL:
                continue
            event = self.static_row(EVENT_TABLE_RVA, ordinal)
            rule, = self.unpack(event + 0x48, "Q")
            if rule and self.unpack(rule + 0x08, "B") == (0,):
                trade_events.append((ordinal, rule))

        if not trade_events:
            # The game gates price adjustments on the active rule, even when
            # the previous event's group rates are still stored in the vector.
            return None
        if len(trade_events) != 1:
            raise RuntimeError(f"NATIVE_PRICE_EXPECTED_ONE_TRADE_EVENT found={len(trade_events)}")
        ordinal, rule = trade_events[0]
        regions, count = self.unpack(rule + 0x50, "QI")
        event_regions = set(self.unpack(regions, f"{count}H")) if count else set()
        entries, count = self.unpack(active + 0x98, "QI")
        group_rates = {}
        for index in range(count):
            group, rate = self.unpack(entries + index * 0x10, "H6xq")
            if group in group_rates:
                raise RuntimeError(f"NATIVE_PRICE_DUPLICATE_EVENT_GROUP group={group}")
            group_rates[group] = rate
        return ordinal, event_regions, group_rates

    def event_rates(self, region_ordinal):
        event = self.trade_event()
        if event is None:
            raise RuntimeError("NATIVE_PRICE_NO_ACTIVE_TRADE_EVENT")
        ordinal, regions, group_rates = event
        if all(region not in regions for region, _ in self.region_lineage(region_ordinal)):
            raise RuntimeError(f"NATIVE_PRICE_EVENT_OUTSIDE_REGION event={ordinal} region={region_ordinal}")
        return ordinal, group_rates

    def active_player(self):
        context, = self.unpack(self.image_base + GAME_CONTEXT_RVA, "Q")
        if not context:
            return None
        manager, = self.unpack(context + 0x30, "Q")
        if not manager:
            return None
        player, = self.unpack(manager + 0x50, "Q")
        return player or None

    def player_components(self):
        player = self.active_player()
        if player is None:
            raise RuntimeError("NATIVE_PRICE_ACTIVE_PLAYER_UNAVAILABLE")
        components, = self.unpack(player + 0x68, "Q")
        return components

    def sell_bonus(self):
        components = self.player_components()
        effects, = self.unpack(components + 0xF0, "Q")
        self.require_vtable(effects, PLAYER_EFFECTS_VTABLE_RVA)
        entries, count = self.unpack(effects + 0x58, "QI")
        bonus = 0
        for index in range(count):
            entry = entries + index * 0x150
            leveled, direct = self.unpack(entry + 0xE8, "HH")
            effect_index, level = self.unpack(entry + 0x134, "I12xi")
            if direct != INVALID_ORDINAL:
                row = self.static_row(DIRECT_EFFECT_TABLE_RVA, direct)
                table, = self.unpack(row + 0x20, "Q")
                effect, = self.unpack(table + effect_index * 0x10 + 8, "Q")
            elif leveled != INVALID_ORDINAL:
                row = self.static_row(LEVELED_EFFECT_TABLE_RVA, leveled)
                level_count, table = self.unpack(row + 0x20, "i12xQ")
                if not table or not 1 <= level <= level_count:
                    raise RuntimeError(f"NATIVE_SELL_EFFECT_LEVEL_UNVERIFIED effect={leveled} level={level}")
                level_entries, = self.unpack(table + (level - 1) * 0x10, "Q")
                effect, = self.unpack(level_entries + effect_index * 8, "Q")
            else:
                continue
            if self.unpack(effect + 8, "B") != (0x67,):
                continue
            target_count, effect_type, amount = self.unpack(effect + 0xA0, "I4xB7xq")
            if effect_type == 10:
                if target_count:
                    raise RuntimeError("NATIVE_SELL_TARGETED_BONUS_UNVERIFIED")
                bonus += amount
        return bonus

    def store_stock(self, store_ordinal, item_ordinals, direction):
        store = self.static_row(STORE_TABLE_RVA, store_ordinal)
        store_id, ordinal, kind, currency = self.unpack(store, "H2xH8xB3xH")
        if ordinal != store_ordinal or kind != 1 or currency == INVALID_ORDINAL:
            raise RuntimeError(f"NATIVE_PRICE_UNSUPPORTED_STORE store={store_ordinal}")
        if self.unpack(store + 0x48, "I") != (0,):
            raise RuntimeError(f"NATIVE_PRICE_STORE_HAS_ADDITIONAL_RATES store={store_ordinal}")

        entries, count = self.unpack(store + 0x50, "QI")
        stock = {}
        for index in range(count):
            entry = entries + index * STOCK_DATA_SIZE
            self.require_vtable(entry, STOCK_DATA_VTABLE_RVA)
            sell_enabled, buy_enabled, item_reference = self.unpack(entry + 0x35, "BB1xQ")
            enabled = {"BUY": buy_enabled, "SELL": sell_enabled}[direction]
            item, = self.unpack(item_reference + 0x50, "H")
            if item not in item_ordinals or not enabled or self.unpack(item_reference + 0x78, "B") != (0,):
                continue
            if item in stock:
                raise RuntimeError(f"NATIVE_PRICE_DUPLICATE_{direction}_STOCK store={store_ordinal} item={item}")
            stock[item] = self.unpack(entry + 0x10, "qq")

        missing = set(item_ordinals) - stock.keys()
        if missing:
            raise RuntimeError(f"NATIVE_PRICE_{direction}_STOCK_MISSING store={store_ordinal} items={sorted(missing)}")
        return store_id, currency, stock

    def item_price_and_groups(self, item_ordinal, currency):
        item = self.static_row(ITEM_TABLE_RVA, item_ordinal)
        item_id, ordinal = self.unpack(item, "IH")
        if ordinal != item_ordinal:
            raise RuntimeError(f"NATIVE_PRICE_ITEM_ORDINAL_MISMATCH item={item_ordinal} found={ordinal}")
        entries, count = self.unpack(item + 0x198, "QI")
        prices = {}
        for index in range(count):
            price_currency, amount = self.unpack(entries + index * 0x18, "H6xq")
            if price_currency in prices:
                raise RuntimeError(f"NATIVE_PRICE_DUPLICATE_CURRENCY item={item_ordinal} currency={price_currency}")
            prices[price_currency] = amount
        if currency not in prices:
            raise RuntimeError(f"NATIVE_PRICE_CURRENCY_MISSING item={item_ordinal} currency={currency}")
        groups, count = self.unpack(item + 0x1F8, "QI")
        return item_id, prices[currency], self.unpack(groups, f"{count}H") if count else ()


def multiply_price(amount, rate):
    if amount < 0 or rate < 0:
        raise RuntimeError(f"NATIVE_PRICE_UNSUPPORTED_SIGN amount={amount} rate={rate}")
    return (amount * rate + RATE_SCALE // 2) // RATE_SCALE


def event_quote_rows(native, store_ordinal, item_ordinals, direction, group_rates, bonus):
    store_id, currency, stock = native.store_stock(store_ordinal, item_ordinals, direction)
    quotes = []
    for ordinal, (lower_rate, upper_rate) in sorted(stock.items()):
        item_id, currency_price, groups = native.item_price_and_groups(ordinal, currency)
        applied_groups = [group for group in group_rates if group in groups]
        if len(applied_groups) != 1 or group_rates[applied_groups[0]] == 0:
            raise RuntimeError(f"NATIVE_PRICE_EVENT_ADJUSTMENT_UNVERIFIED item={ordinal}")
        group, = applied_groups
        rate = group_rates[group]
        lower_price = multiply_price(currency_price, lower_rate)
        upper_price = multiply_price(currency_price, upper_rate)
        reference_price = (lower_price + upper_price) // 2
        quotes.append({
            "item_ordinal": ordinal,
            "item_id": item_id,
            "currency_price": currency_price,
            "store_rates": [lower_rate, upper_rate],
            "store_price_bounds": [lower_price, upper_price],
            "store_reference_price": reference_price,
            "event_group_ordinal": group,
            "event_delta": rate,
            "unit_price": multiply_price(reference_price, RATE_SCALE + rate + bonus),
        })
        if direction == "SELL":
            quotes[-1]["player_bonus"] = bonus
    return store_id, currency, quotes


def read_event_prices(native, store_ordinal, item_ordinals, direction):
    location = native.store_region(store_ordinal)
    _, _, region_ordinal = location
    event_ordinal, group_rates = native.event_rates(region_ordinal)
    bonus = native.sell_bonus() if direction == "SELL" else 0
    store_id, currency, quotes = event_quote_rows(native, store_ordinal, item_ordinals, direction, group_rates, bonus)
    if native.event_rates(region_ordinal) != (event_ordinal, group_rates):
        raise RuntimeError("NATIVE_PRICE_EVENT_CHANGED_DURING_READ")
    if direction == "SELL" and native.sell_bonus() != bonus:
        raise RuntimeError("NATIVE_SELL_BONUS_CHANGED_DURING_READ")
    return store_id, location, event_ordinal, currency, quotes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--store-ordinal", type=int, required=True)
    parser.add_argument("--item-ordinal", type=int, action="append", required=True)
    parser.add_argument("--direction", choices=("BUY", "SELL"), required=True)
    args = parser.parse_args()
    if sys.platform != "win32" or ct.sizeof(ct.c_void_p) != 8:
        parser.error("64-bit Windows Python is required")
    ordinals = [args.store_ordinal, *args.item_ordinal]
    if args.pid <= 0 or any(not 0 <= ordinal < INVALID_ORDINAL for ordinal in ordinals):
        parser.error("PID must be positive and each ordinal must be between 0 and 65534")

    open_process = runtime.win32_function("kernel32", "OpenProcess", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD)
    close_handle = runtime.win32_function("kernel32", "CloseHandle", wt.BOOL, wt.HANDLE)
    handle = open_process(runtime.PROCESS_QUERY_INFORMATION | runtime.PROCESS_VM_READ, False, args.pid)
    if not handle:
        raise ct.WinError(ct.get_last_error())
    try:
        image, base = runtime.identify_image(handle)
        native = NativePriceData(handle, base)
        store_id, location, event, currency, quotes = read_event_prices(
            native, args.store_ordinal, args.item_ordinal, args.direction
        )
        node, node_region, territory = location
        runtime.emit(
            f"event_{args.direction.lower()}_prices", pid=args.pid, path=str(image), sha256=runtime.IMAGE_SHA256,
            store_ordinal=args.store_ordinal, store_id=store_id, faction_node_ordinal=node,
            node_region_ordinal=node_region, region_ordinal=territory,
            event_ordinal=event, currency_ordinal=currency, quotes=quotes,
        )
    finally:
        close_handle(handle)


if __name__ == "__main__":
    main()
