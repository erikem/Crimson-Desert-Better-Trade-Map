"""Build the native trade controls for the world map."""

import argparse
import copy
import hashlib
from io import BytesIO
import json
import math
from pathlib import Path
import re
import struct
import sys
import zipfile

from probe_assets import ITEM_LANGUAGE_ARCHIVES, ITEM_ICON_KEY_OFFSET, TABLE_PATH, read_item_localization


MAP_PATH = "ui/bin__/worldmapview_game.uibinary"
EDITOR_PATH = "ui/bin__/basecontrollereditor_component_game.uibinary"
CURSOR_PATH = "ui/cursor/cd_common_mouse_cursor_normal.ani"
CURSOR_SHA256 = "db4faec24397f47ea876b421c339963019c79eaa257cb146c8eb8c3df1f48209"
MAP_SHA256 = "ce7d818df332b6b0d59541a9987c063e300166d47864b4ed45d5edc0a73cbceb"
PACKAGE = "Better Trade Map"
VERSION = "1.0.0"
SEARCH_MAX_LENGTH = 2048
FONT_SIZES = range(12, 19)
ACTUAL_FONT_SIZES = range(min(FONT_SIZES) - 3, max(FONT_SIZES) + 3)
RASTER_FONT_PX = 18
LANGUAGES = tuple(ITEM_LANGUAGE_ARCHIVES)
FONT_CONFIGS = ("ui/xml/uibaseconfig.xml", "ui/xml/uigameconfig.xml")
def catalog_rows(game, cdmw, read_entry, parse_archive, goods):
    from cdmw.core.stringinfo_table import parse_stringinfo
    from cdmw.core.structured_binary_editor import parse_pabgh_table

    names = read_item_localization(game, cdmw)
    files = {entry.path: entry for entry in parse_archive(game / "0008" / "0.pamt")}
    item_header = read_entry(files[f"{TABLE_PATH}/iteminfo.staticinfoheader"])[0]
    item_body = read_entry(files[f"{TABLE_PATH}/iteminfo.staticinfobody"])[0]
    string_header = read_entry(files[f"{TABLE_PATH}/stringinfo.staticinfoheader"])[0]
    string_body = read_entry(files[f"{TABLE_PATH}/stringinfo.staticinfobody"])[0]
    strings = {row.key: row.text for row in parse_stringinfo(string_body, string_header)}
    items = {row.row_id: row.offset for row in parse_pabgh_table(item_header, payload=item_body).rows}
    def icon(item):
        key, = struct.unpack_from("<I", item_body, items[item] + ITEM_ICON_KEY_OFFSET)
        return strings[key].lower()

    rows = []
    for item, sides in goods.items():
        raw, = struct.unpack_from("<I", item_body, items[item] + 69)
        packed, = struct.unpack_from("<I", item_body, items[raw] + 93)
        if packed != item:
            raise ValueError(f"Unverified unpackaged trade item {raw} for {item}")
        rows.append((names[item].removeprefix("Packaged "), item, icon(item), sides, raw, icon(raw)))
    return sorted(rows, key=lambda row: (row[0].casefold(), row[1]))



PANEL_MIN_WIDTH = 500
PANEL_INITIAL_WIDTH = 736
PANEL_MAX_WIDTH = 820
POST_FILTER_WIDTH = 15
POST_FILTER_HEIGHT = 13
POST_FILTER_GAP = 4
GEOMETRY = (
    ("X", "left", 257, 0, 100 / 256, "%"),
    ("Y", "top", 257, 0, 100 / 256, "%"),
    ("W", "width", (PANEL_MAX_WIDTH - PANEL_MIN_WIDTH) // 2 + 1, PANEL_MIN_WIDTH, 2, "px"),
    ("H", "height", 181, 280, 3, "px"),
    ("Scroll", "top", 101, 0, 1, "%"),
)
BUY_COLOR = "#ffad72"
SELL_COLOR = "#a1dafa"
CARGO_SLOTS = 19
PRICE_WIDTHS = 520
AMOUNT_WIDTHS = 144
UNIT_WIDTHS = 96
UNIT_ICON_SPACE = 15
UNIT_COLUMN_GAP = 8
CURRENCY_ICON_SPACE = 19
PRICE_WIDTH_STEP = 2
PRICE_TEXT_INSET = 2
PRICE_NAME_LEFT = 26
PRICE_NAME_GAP = 12
PRICE_AMOUNT_RIGHT = 23
PRICE_MEDAL_GUTTER = 17
PRICE_ROUTE_GUTTER = 20
PRICE_BLOCK_INSET = PRICE_NAME_LEFT + PRICE_NAME_GAP + PRICE_AMOUNT_RIGHT + CURRENCY_ICON_SPACE
ROW_LAYOUT_INSET = 2
ROW_BODY_INSET = 12
STOCK_ICON_SIZE = 23
TAB_ICON_GAP = 3
TRADE_COLUMNS = (("Buy", "BUY", 67, BUY_COLOR, "#4d3929"),
                 ("Sell", "SELL", 20, SELL_COLOR, "#293e4d"))
STOCK_COLUMNS = (
    ("Horse", "cd_Icon_map_horse", 256),
    ("Wagons", "cd_Icon_map_gimmick_carriage_00", 210),
    ("Camp Storage", "cd_Icon_map_gimmick_bsecamp_warehouse_box_00", 164),
    ("Unpackaged", "cd_Icon_Character_Kliff_Silhouette_00", 118),
)
STOCK_COLUMN_WIDTH = 43
PROFIT_COLUMN_RIGHT = 314
PROFIT_COLUMN_WIDTH = 122
COMPACT_TABLE_STEPS = 4
PANEL_FONT_PX = 15
TITLE_FONT_PX = 17
QUANTITY_FONT_PX = 12


def add_panel(document, iter_nodes, goods, stores, search_input, fonts, translations, language_fonts):
    nodes = {node["id"]: node for _, node in iter_nodes(document)}
    parent = nodes["WorldMapPageWrap"]
    template = nodes["ManagementConditionText"]
    rules = []
    bindings = {}
    constrained_captions = {
        "HeadingBuy": 43, "HeadingSell": 43,
    }

    def measure(text, size):
        return max(font.getlength(text) for font in fonts) * size / RASTER_FONT_PX

    def add(node_id, parent, style="", text="", css=("no-pickable", "font-text-minor-white")):
        caption = re.fullmatch(r"Clear|SetAll|ShowSelected|HideUnavailable|BothWaysOnly|Cargo(?:Tab\d+|Apply\d+)", node_id)
        if caption and text:
            backing = add(node_id, parent, re.sub(r"font-size: \d+px;", "", style), css=css)
            color = re.search(r"(?<![-\w])color: [^;]+;", style)
            spacing = re.search(r"line-height: [^;]+;", style)
            add(node_id + "Caption", backing,
                "position: absolute; left: 0px; top: 0px; width: 100%; height: 100%; text-align: center; "
                + (color[0] if color else "") + (spacing[0] if spacing else ""), text)
            return backing
        node = copy.deepcopy(template)
        node.update(id=f"BtmNative{node_id}", classes=list(css), children=[], texts=[text] if text else None)
        parent["children"].append(node)
        if text in translations and not re.fullmatch(r"Name\d+|WagonName|CargoStatus|SettingsLanguageValue", node_id):
            bindings[node["id"]] = text
        if text and "font-size:" not in style and "btm-font-price" not in css and "btm-scale-left" not in css:
            style += " " + text_size()
        role = None
        if re.fullmatch(r"Name\d+|Empty", node_id):
            role = "Table"
        elif node_id == "SearchPlaceholder":
            role = "SearchPlaceholder"
        elif node_id == "Search":
            role = "Search"
        elif node_id == "Title":
            role = "Title"
        elif node_id.startswith("CargoCount_"):
            role = "Quantity"
        elif re.fullmatch(r"Heading.*|(?:Clear|SetAll|ShowSelected|HideUnavailable|BothWaysOnly|Cargo(?:Tab\d+|Apply\d+))Caption|CargoStatus|Wagon(?:Name|OptionName\d+)", node_id):
            role = "Window"
        if role and role != "Search":
            style = re.sub(r"font-size: \d+px;", "", style)
            default_size = {"Title": TITLE_FONT_PX, "Quantity": QUANTITY_FONT_PX}.get(role, PANEL_FONT_PX)
            node["classes"].extend(("btm-role-" + role.lower(), f"btm-font-{default_size}"))
        if (role and role != "Search") or "btm-font-price" in css:
            alignment = "right" if "text-align: right" in style else "center" if "text-align: center" in style else "left"
            node["classes"].append("btm-scale-" + alignment)
        if "font-text-minor-white" in node["classes"]:
            node["classes"][node["classes"].index("font-text-minor-white")] = "btm-text"
            if text:
                node["classes"].append("btm-locale-0")
        caption_limit = constrained_captions.get(node_id)
        if re.fullmatch(r"CargoTab\d+Caption", node_id):
            caption_limit = math.floor(PANEL_MIN_WIDTH * 0.243) - STOCK_ICON_SIZE - TAB_ICON_GAP
        if re.fullmatch(r"CargoApply\d+Caption", node_id):
            caption_limit = math.floor(PANEL_MIN_WIDTH * 0.32) - 6
        if caption_limit:
            for language, localized in enumerate(translations[text]):
                width = language_fonts[language].getlength(localized)
                for size in FONT_SIZES:
                    if width * size / RASTER_FONT_PX > caption_limit:
                        scale = caption_limit / width
                        rules.append(f"#{node['id']}.btm-font-{size}.btm-locale-{language} {{ transform: scale({scale:.9g}); }}")
        if style:
            rules.append(f"#{node['id']} {{ {style} }}")
        return node

    def text_size(size=PANEL_FONT_PX):
        return f"font-size: {size}px; white-space: nowrap;"

    def rounded_square(prefix, parent, inset, size, color):
        for index, (dx, dy, width, height) in enumerate(
                ((2, 0, size - 4, size), (1, 1, size - 2, size - 2), (0, 2, size, size - 4))):
            add(f"{prefix}Curve{index}", parent,
                f"position: absolute; left: {inset + dx}px; top: {inset + dy}px; width: {width}px; height: {height}px; background-color: {color};")

    def inside_outline(prefix, parent, color):
        for edge, geometry in (
                ("Top", "left: 0px; right: 0px; top: 0px; height: 1px;"),
                ("Bottom", "left: 0px; right: 0px; bottom: 0px; height: 1px;"),
                ("Left", "top: 0px; bottom: 0px; left: 0px; width: 1px;"),
                ("Right", "top: 0px; bottom: 0px; right: 0px; width: 1px;")):
            add(prefix + edge, parent, f"position: absolute; {geometry} background-color: {color};")

    def menu_indicator(key, row, top):
        add(key, row,
            f"position: absolute; left: 9px; top: {top}px; width: 6px; height: 6px; border-radius: 50%; background-color: #65584c;",
            css=("no-pickable", "btm-menu-indicator"))

    def pixel_icon(prefix, parent, pixels, color="#ebd5b6", anchor="left: 9px; top: 5px;"):
        icon = add(prefix, parent, f"position: absolute; {anchor} width: {len(pixels[0])}px; height: {len(pixels)}px;")
        for y, line in enumerate(pixels):
            for run in re.finditer(r"#+", line):
                add(f"{prefix}_{y}_{run.start()}", icon,
                    f"position: absolute; top: {y}px; left: {run.start()}px; width: {len(run[0])}px; height: 1px; background-color: {color};")

    control_symbols = {
        "−": ("#########", "#########"),
        "+": ("...##....", "...##....", "...##....", "#########", "#########",
              "...##....", "...##....", "...##...."),
        "‹": ("....##", "...##.", "..##..", ".##...", "##....",
              ".##...", "..##..", "...##.", "....##"),
        "×": ("##....##", ".##..##.", "..####..", "...##...",
              "..####..", ".##..##.", "##....##"),
    }
    control_symbols["›"] = tuple(row[::-1] for row in control_symbols["‹"])

    def control_symbol(key, owner, symbol):
        pixel_icon(key + "Icon", owner, control_symbols[symbol], "#f6f0f0",
                   "left: 50%; top: 50%; translate-x: -50%; translate-y: -50%;")
        if key in ("Minimize", "SettingsMinimize"):
            add(key + "ExpandStroke", owner,
                "position: absolute; left: 50%; top: 50%; translate-x: -50%; translate-y: -50%; "
                "width: 2px; height: 9px; background-color: #f6f0f0;",
                css=("no-pickable", "btm-hidden"))

    def add_settings(parent):
        def reset_icon(key, button):
            add(key, button, "position: absolute; left: 7px; top: 4px; width: 15px; height: 15px; "
                "background-image: textureid(cd_uitexture_bossrush_challenge_retry_icon); background-size: 100% 100%;")

        settings = add("Settings", parent, "position: absolute; left: 36%; top: 13%; width: 520px; height: 702px; background-color: #28221cf9; border: 1px solid #b18a5d;",
                       css=("no-pickable", "btm-hidden"))
        add("SettingsHeader", settings, "position: absolute; left: 0px; top: 0px; width: 442px; height: 36px;")
        add("SettingsTitle", settings, "position: absolute; left: 13px; top: 8px;", "Trade Overlay Settings")

        def button(owner, key, caption, x, y, width, fill="#493929"):
            node = add("Settings" + key, owner,
                       f"position: absolute; left: {x}px; top: {y}px; width: {width}px; height: 23px; line-height: 23px; text-align: center; background-color: {fill}; border-radius: 3px;",
                       "" if caption in control_symbols else caption)
            if caption in control_symbols:
                control_symbol("Settings" + key, node, caption)
            return node

        button(settings, "Minimize", "−", 450, 6, 29)
        button(settings, "Cancel", "×", 484, 6, 29)
        body = add("SettingsBody", settings, "position: absolute; top: 36px; left: 0px; width: 100%; height: 666px;")
        for y in (0, 156, 234, 329, 426, 481, 557, 619):
            add(f"SettingsSeparator{y}", body,
                f"position: absolute; top: {y}px; left: 12px; right: 12px; height: 1px; background-color: #735c44;")
        for y, caption in ((9, "Font Sizes"), (166, "Hotkeys"), (244, "Best Prices"), (339, "Show On")):
            add(f"SettingsHeading{y}", body, f"position: absolute; top: {y}px; left: 12px; color: #f3d5a8;", caption)
        for index, caption in enumerate(("Map labels", "Goods table", "Headings and buttons", "Search field")):
            y = 36 + 28 * index
            add(f"SettingsFontLabel{index}", body, f"position: absolute; top: {y}px; left: 12px; height: 23px; line-height: 23px;", caption)
            button(body, f"Smaller{index}", "−", 367, y, 27)
            add(f"SettingsValue{index}", body,
                f"position: absolute; top: {y}px; left: 398px; width: 43px; height: 23px; line-height: 23px; text-align: center; {text_size()}", "15")
            button(body, f"Larger{index}", "+", 445, y, 27)
            reset_icon(f"SettingsFontResetIcon{index}", button(body, f"FontReset{index}", "", 481, y, 29))
        add("SettingsHotkey", body, "position: absolute; left: 12px; top: 194px; width: 176px; height: 23px; line-height: 23px; text-align: center; background-color: #44382c;", "F12")
        add("SettingsHotkeyCaption", body, "position: absolute; left: 198px; top: 194px; height: 23px; line-height: 23px;", "Show/Hide Trade Overlay")
        for index, caption in enumerate(("No Best Prices", "Best Price", "2 Best Prices", "3 Best Prices")):
            x = 12 + 240 * (index % 2)
            y = 273 + 27 * (index // 2)
            control = add(f"SettingsMedal{index}", body,
                          f"position: absolute; top: {y}px; left: {x}px; width: 220px; height: 23px;")
            add(f"SettingsMedalLabel{index}", control, "position: absolute; left: 21px; top: 1px;", caption)
            add(f"SettingsMedalBox{index}", control, "position: absolute; left: 0px; top: 5px; width: 13px; height: 13px; border: 1px solid #b18a5d; border-radius: 50%;")
            add(f"SettingsMedalMark{index}", control, "position: absolute; left: 3px; top: 8px; width: 7px; height: 7px; border-radius: 50%; background-color: #ffdb97;",
                css=("no-pickable", "btm-hidden"))
        reset_icon("SettingsMedalsResetIcon", button(body, "MedalsReset", "", 481, 242, 29))
        for index, (caption, x, y) in enumerate((("All", 12, 368), ("Quests", 164, 368), ("Environment", 316, 368),
                                                ("Factions", 12, 392), ("Trade", 164, 392))):
            control = add(f"SettingsTab{index}", body, f"position: absolute; left: {x}px; top: {y}px; width: {190 if index == 2 else 150}px; height: 23px;")
            add(f"SettingsTabBox{index}", control,
                f"position: absolute; top: 5px; left: 0px; height: 13px; width: 13px; border: 1px solid {'#847461' if index == 4 else '#b18a5d'}; border-radius: 2px;")
            add(f"SettingsTabMark{index}", control,
                f"position: absolute; top: 8px; left: 3px; height: 7px; width: 7px; background-color: {'#a69580' if index == 4 else '#ffdb97'};",
                css=("no-pickable",) if index == 4 else ("no-pickable", "btm-hidden"))
            add(f"SettingsTabLabel{index}", control,
                f"position: absolute; left: 21px; top: 1px; {'color: #b6a895;' if index == 4 else ''}", caption)
        reset_icon("SettingsTabsResetIcon", button(body, "TabsReset", "", 481, 337, 29))
        add("SettingsCheatHeading", body, "position: absolute; top: 491px; left: 12px; color: #f3d5a8;", "Cheat Mode")
        for key, y, label in (
                ("Availability", 443, "Disable unavailable trade actions"),
                ("Reveal", 521, "Show prices at undiscovered posts")):
            toggle = add("Settings" + key, body,
                         f"position: absolute; left: 12px; top: {y}px; right: 12px; height: 23px;")
            add(f"Settings{key}Box", toggle, "position: absolute; top: 5px; left: 0px; height: 13px; width: 13px; border: 1px solid #b18a5d; border-radius: 2px;")
            add(f"Settings{key}Mark", toggle, "position: absolute; top: 8px; left: 3px; height: 7px; width: 7px; background-color: #ffdb97;",
                css=("no-pickable", "btm-hidden"))
            add(f"Settings{key}Label", toggle, "position: absolute; left: 21px; top: 1px;", label)
        add("SettingsLanguageLabel", body, "position: absolute; left: 12px; top: 576px; height: 23px; line-height: 23px;", "Language")
        button(body, "LanguagePrev", "‹", 246, 576, 29)
        add("SettingsLanguageValue", body,
            "position: absolute; left: 279px; top: 576px; width: 158px; height: 23px; line-height: 23px; text-align: center;", "English")
        button(body, "LanguageNext", "›", 442, 576, 29)
        reset_icon("SettingsLanguageResetIcon", button(body, "LanguageReset", "", 481, 576, 29))
        add("SettingsError", body, "position: absolute; left: 12px; top: 635px; color: #ffab87;",
            "Settings could not be saved", css=("no-pickable", "font-text-minor-white", "btm-hidden"))
        button(body, "Discard", "Cancel", 304, 632, 96)
        button(body, "Apply", "Apply", 410, 632, 98, "#705133")
        rules.append("#BtmNativeSettings.btm-minimized { height: 36px; }")

    map_labels = add("Labels", parent, "position: absolute; left: 0px; top: 0px; width: 100%; height: 100%;")
    outer = add("Panel", parent, f"position: absolute; left: 60%; top: 160px; width: {PANEL_INITIAL_WIDTH}px; height: 446px; background-color: #24201aee; border: 1px solid #816847;",
                css=("no-pickable", "btm-font-15"))
    panel = outer
    add("Header", panel, "position: absolute; left: 0px; top: 0px; right: 85px; height: 36px;")
    add("Title", panel, f"position: absolute; left: 14px; top: 7px; width: 260px; height: 24px; {text_size(TITLE_FONT_PX)}", "Trade Filters")
    minimize = add("Minimize", panel,
                   "position: absolute; right: 5px; top: 4px; width: 36px; height: 28px; background-color: #413223;")
    control_symbol("Minimize", minimize, "−")
    gear = add("Gear", panel, "position: absolute; right: 45px; top: 4px; width: 36px; height: 28px; background-color: #413223;")
    pixel_icon("GearIcon", gear, (".......###.......", "...#...###...#...", "..###..###..###..",
              ".#####.###.#####.", "..#############..", "...###.....###...", "....#.......#....",
              "#####.......#####", "#####.......#####", "#####.......#####", "....#.......#....",
              "...###.....###...", "..#############..", ".#####.###.#####.", "..###..###..###..",
              "...#...###...#...", ".......###......."))
    panel = add("Contents", panel, "position: absolute; left: 0px; top: 36px; bottom: 0px; width: 100%;")
    grip = add("Resize", panel, "position: absolute; right: 0px; bottom: 0px; width: 14px; height: 14px;")
    for index, (length, offset) in enumerate(((4, 2), (8, 4), (12, 6))):
        add(f"ResizeLine{index}", grip,
            f"position: absolute; right: {offset - length / 2:g}px; bottom: {offset}px; width: {length}px; height: 1px; transform: rotate(-45deg); background-color: #d6b68c;")
    keys = add("Keys", outer, "display: none;")
    add_settings(parent)
    tooltip = add("Tooltip", parent,
                  "position: absolute; left: 0%; top: 0%; width: 460px; height: 28px; "
                  "background-color: #2d241c; border: 1px solid #b18a5d; border-radius: 3px;",
                  css=("no-pickable", "btm-hidden"))
    add("TooltipText", tooltip,
        "position: absolute; left: 9px; top: 0px; width: 640px; height: 27px; line-height: 27px; white-space: nowrap;",
        " ", css=("no-pickable", "font-text-minor-white", "btm-scale-left", "btm-font-13"))

    rules.append(".btm-text { font-family: Basefont; color: #f6f0f0; text-shadow: 2px 2px 1px #181818; opacity: 1; }")
    for index, _ in enumerate(LANGUAGES):
        css = f"btm-locale-{index}"
        add(f"LocaleKey{index}", keys, css=(css,))
        rules.append(f".btm-text.{css} {{ font-family: BtmLocale{index}; }}")
        for side in ("left", "center", "right"):
            rules.append(f".btm-scale-{side}.{css} {{ font-family: BtmLocale{index}; }}")
    for role in ("Table", "Search", "Title", "Window", "Quantity", "SearchPlaceholder"):
        add(f"FontRole{role}", keys, css=("btm-role-" + role.lower(),))
    add("FontTextClass", keys, css=("btm-scale-left",))
    for side, origin in (("left", 0), ("center", 50), ("right", 100)):
        rules.append(f".btm-scale-{side} {{ font-family: Basefont; font-size: {RASTER_FONT_PX}px; transform-origin: {origin}% 50%; }}")
    for size in ACTUAL_FONT_SIZES:
        css = f"btm-font-{size}"
        add(f"FontSize{size}", keys, css=(css,))
        for side in ("left", "center", "right"):
            rules.append(f".btm-scale-{side}.{css} {{ transform: scale({size / RASTER_FONT_PX:.9g}); }}")
    for size in FONT_SIZES:
        css = f"btm-font-{size}"
        height = max(21, size + 7)
        center = (height - 16) // 2
        icon_top = center - (size - 12) / 12
        medal_top = center + 0.75 - (size - 12) / 24
        rules += [f".btm-price-row.{css} {{ height: {height}px; }}",
                  f".btm-font-price.{css} {{ height: {height}px; line-height: {height}px; }}",
                  f".btm-price-icon.{css} {{ top: {icon_top:.4g}px; }}",
                  f".btm-price-medal.{css} {{ top: {medal_top:.4g}px; }}",
                  f"#BtmNativePanel.{css} {{ min-width: {PANEL_MIN_WIDTH}px; }}"]
    add("Hidden", keys, css=("btm-hidden",))
    add("MinimizedClass", keys, css=("btm-minimized",))
    add("CargoExpandedClass", keys, css=("btm-cargo-expanded",))
    add("CargoWagonClass", keys, css=("btm-cargo-wagon",))
    add("CargoActiveClass", keys, css=("btm-cargo-active",))
    add("PriceCompactClass", keys, css=("btm-price-compact",))
    add("PriceRouteClass", keys, css=("btm-price-route",))
    add("FilterOnKey", keys, css=("btm-filter-on",))
    add("FilterMenuAboveKey", keys, css=("btm-filter-menu-above",))
    add("RowLightKey", keys, css=("btm-row-light",))
    for index in range(len(STOCK_COLUMNS) + 1):
        add(f"NameStopKey{index}", keys, css=(f"btm-name-stop-{index}",))
    for step in range(COMPACT_TABLE_STEPS + 1):
        compact = f"btm-table-width-{step}"
        add(f"TableWidthKey{step}", keys, css=(compact,))
        target = f".{compact}"
        profit_right = PROFIT_COLUMN_RIGHT - 5 * step
        profit_width = PROFIT_COLUMN_WIDTH - 13 * step
        stock_width = STOCK_COLUMN_WIDTH - step
        name_padding = 5
        name_bounds = [profit_right - ROW_LAYOUT_INSET + profit_width + name_padding]
        for index, (_, _, right) in enumerate(STOCK_COLUMNS):
            offset = right - (4 - index) * step + ROW_BODY_INSET - ROW_LAYOUT_INSET
            rules.append(f".btm-stock-heading-{index}{target} {{ right: {offset}px; width: {stock_width}px; }}")
            value_right = offset - ROW_LAYOUT_INSET
            rules.append(f".btm-stock-value-{index}{target} {{ right: {value_right}px; width: {stock_width}px; }}")
            name_bounds.append(value_right + stock_width + name_padding)
        for suffix, _, right, _, _ in TRADE_COLUMNS:
            offset = right - (step if suffix == "Buy" else 0) - ROW_LAYOUT_INSET
            rules.append(f".btm-action-heading-{suffix.lower()}{target} {{ right: {offset}px; width: 47px; }}")
            button_right = offset + (43 - 22) / 2
            rules.append(f".btm-action-cell-{suffix.lower()}{target} {{ right: {button_right:g}px; }}")
            if suffix == "Buy":
                rules.append(f".btm-table-name{target} {{ right: {button_right + 22 + name_padding:g}px; }}")
        for index, right in enumerate(name_bounds):
            rules.append(f".btm-table-name{target}.btm-name-stop-{index} {{ right: {right}px; }}")
        rules += [
            f".btm-profit-heading{target} {{ right: {profit_right}px; width: {profit_width}px; }}",
            f".btm-profit{target} {{ right: {profit_right - ROW_LAYOUT_INSET}px; width: {profit_width}px; }}",
        ]

    add("PriceRouteEdgeClass", keys, css=("btm-price-route-edge",))
    add("ProfitActiveClass", keys, css=("btm-profit-active",))
    add("StockFilterActiveClass", keys, css=("btm-stock-filter-active",))
    rules += [".btm-dropdown { background-color: #2d251fff; border: 1px solid #b18a5d; border-radius: 5px; }",
              ".btm-menu-row.btm-filter-on { background-color: #665038; }",
              ".btm-menu-indicator.btm-filter-on { background-color: #f0ca8a; }",
              "#BtmNativeFilterMenuButton.btm-filter-on { background-color: #665038; }",
              "#BtmNativeFilterMenu.btm-filter-menu-above { top: -197px; }",
              ".btm-goods-row { background-color: #29231c; }",
              ".btm-goods-row.btm-row-light { background-color: #32291f; }",
              ".btm-hidden { display: none; }", "#BtmNativePanel.btm-minimized { height: 36px; }",

              ".btm-stock-heading.btm-stock-filter-active { background-color: #354e5c; }",
              ".btm-stock-filter-icon.btm-stock-filter-active { background-color: #a1dafa; background-blend-mode: multiply; }",
              ".btm-price-value-icon { width: 13px; height: 13px; }",
              ".btm-price-currency { width: 16px; height: 16px; }",
              ".btm-price-content { right: 0px; }",
              f".btm-price-content.btm-price-route {{ right: {PRICE_ROUTE_GUTTER}px; }}",
              ".btm-price-route-icon { right: 22px; }",
              ".btm-price-route-icon.btm-price-route-edge { right: 5px; }",
              ".btm-profit.btm-profit-active { color: #ffb7bf; background-color: #58383c; }",
              "#BtmNativeList.btm-cargo-expanded { top: 122px; }",
              "#BtmNativeList.btm-cargo-wagon { top: 154px; }",
              "#BtmNativeCargo.btm-cargo-wagon { height: 121px; }",
              "#BtmNativeCargoStrip.btm-cargo-wagon { top: 36px; }",
              ".btm-cargo-tab.btm-cargo-active { background-color: #3b3024; }",
              ".btm-price-label { display: flex; flex-direction: column; background-color: #161310b8; border-radius: 4px; padding-top: 3px; padding-bottom: 3px; }",
              ".btm-price-label.btm-hidden { display: none; }"]
    cargo = add("Cargo", panel, "position: absolute; top: 30px; height: 89px; left: 5px; right: 5px; background-color: #3b3024; border: 1px solid #b68f5d;",
                css=("no-pickable", "btm-hidden"))
    for key, offset in (("amount", CURRENCY_ICON_SPACE), ("currency", 0),
                        ("units", UNIT_ICON_SPACE), ("unit-icon", 0)):
        rules.append(f".btm-price-{key} {{ right: {PRICE_AMOUNT_RIGHT + offset}px; }}")
        rules.append(f".btm-price-{key}.btm-price-compact {{ right: {PRICE_AMOUNT_RIGHT + offset - PRICE_MEDAL_GUTTER}px; }}")
    for size in FONT_SIZES:
        height = max(21, size + 7)
        rules.append(f".btm-price-value-icon.btm-font-{size} {{ top: {(height - 13) / 2:g}px; }}")
        rules.append(f".btm-price-currency.btm-font-{size} {{ top: {(height - 16) / 2:g}px; }}")
        rules.append(f".btm-price-route-icon.btm-font-{size} {{ top: {(height - 18) / 2:g}px; }}")

    def stock_icon(key, parent, texture, anchor, css=("no-pickable",)):
        return add(key, parent, f"position: absolute; {anchor} width: {STOCK_ICON_SIZE}px; height: {STOCK_ICON_SIZE}px; "
                   f"background-image: textureid({texture}); background-size: 100% 100%;",
                   css=css)

    for index, (caption, texture, _) in enumerate(STOCK_COLUMNS):
        tab = add(f"CargoTab{index}", panel,
                  f"position: absolute; left: {1.2 + index * 24.5:.2f}%; width: 24.3%; top: 3px; height: 27px;",
                  css=("no-pickable", "btm-cargo-tab"))
        group = add(f"CargoTabGroup{index}", tab,
                    "position: absolute; left: 50%; translate-x: -50%; top: 0px; height: 27px;",
                    css=("no-pickable", "btm-role-window", "btm-font-15", "btm-locale-0"))
        for language, localized in enumerate(translations[caption]):
            for size in FONT_SIZES:
                width = STOCK_ICON_SIZE + TAB_ICON_GAP + math.ceil(language_fonts[language].getlength(localized) * size / RASTER_FONT_PX)
                width = min(width, math.floor(PANEL_MIN_WIDTH * 0.243))
                rules.append(f"#{group['id']}.btm-font-{size}.btm-locale-{language} {{ width: {width}px; }}")
        stock_icon(f"CargoTabIcon{index}", group, texture, "left: 0px; top: 2px;")
        add(f"CargoTab{index}Caption", group,
            f"position: absolute; left: {STOCK_ICON_SIZE + TAB_ICON_GAP}px; right: 0px; top: 0px; height: 27px; line-height: 26px;", caption)
        frame = add(f"CargoTabFrame{index}", tab, "position: absolute; left: 0px; right: 0px; top: 0px; height: 28px;",
                    css=("no-pickable", "btm-hidden"))
        add(f"CargoTabTop{index}", frame,
            "position: absolute; left: 0px; right: 0px; top: 0px; height: 1px; background-color: #b68f5d;")
        for edge in ("Left", "Right"):
            add(f"CargoTab{edge}{index}", frame,
                f"position: absolute; {edge.lower()}: 0px; top: 1px; width: 1px; height: 26px; background-color: #b68f5d;")
        add(f"CargoTabSeam{index}", frame,
            "position: absolute; left: 1px; right: 1px; top: 27px; height: 1px; background-color: #3b3024;")
    rules.append(".btm-cargo-tab { background-color: #2f2821; }")
    for index, (caption, color, fill) in enumerate((("All Buy", BUY_COLOR, "#654633"),
                                                  ("All Sell", SELL_COLOR, "#38566a"),
                                                  ("Buy and Sell", "#f6f0f0", "#51402e"))):
        add(f"CargoApply{index}", cargo,
            f"position: absolute; left: {1.2 + index * 32.53:.2f}%; width: 32%; bottom: 5px; height: 25px; background-color: {fill}; color: {color}; border-radius: 3px; text-align: center; line-height: 24px; {text_size()}",
            caption)
    strip = add("CargoStrip", cargo, "position: absolute; top: 3px; left: 0px; width: 100%; height: 51px;",
                css=("no-pickable", "btm-cargo-strip"))
    add("CargoStatus", strip, "position: absolute; top: 8px; left: 30px; right: 30px; height: 30px;", "No trade goods")
    for key, symbol, edge in (("Previous", "‹", "left"), ("Next", "›", "right")):
        node = add(f"Cargo{key}", strip, f"position: absolute; {edge}: 3px; top: 6px; width: 23px; height: 34px;")
        control_symbol(f"Cargo{key}", node, symbol)
    selector = add("WagonSelector", cargo, "position: absolute; top: 4px; left: 9px; right: 9px; height: 28px; background-color: #51402e;")
    inside_outline("WagonSelectorEdge", selector, "#ad8e67")
    add("WagonName", selector, f"position: absolute; left: 9px; right: 29px; top: 1px; height: 24px; line-height: 24px; {text_size()}", "Wagon")
    arrow = add("WagonChevron", selector,
                "position: absolute; right: 9px; top: 10px; width: 11px; height: 6px;")
    for index in range(6):
        add(f"WagonArrowLine{index}", arrow,
            f"position: absolute; left: {index}px; top: {index}px; width: {11 - 2 * index}px; height: 1px; background-color: #ebd5b6;")
    wagon_menu = add("WagonMenu", cargo,
                     "position: absolute; top: 32px; left: 9px; right: 9px; height: 94px;",
                     css=("no-pickable", "btm-dropdown", "btm-hidden"))
    for index in range(3):
        option = add(f"WagonOption{index}", wagon_menu,
                     f"position: absolute; top: {4 + index * 24}px; left: 6px; right: 6px; height: 23px; border-radius: 3px;",
                     css=("no-pickable", "btm-menu-row", "btm-hidden"))
        menu_indicator(f"WagonOptionIndicator{index}", option, 8)
        add(f"WagonOptionName{index}", option,
            "position: absolute; top: 0px; left: 24px; right: 7px; height: 23px; line-height: 22px;")
    pages = add("WagonPages", wagon_menu, "position: absolute; top: 76px; left: 6px; right: 6px; height: 18px;",
                css=("no-pickable", "btm-hidden"))
    add("WagonPagesDivider", pages, "position: absolute; left: 6px; right: 6px; top: 0px; height: 1px; background-color: #6f563d;")
    for key, caption, edge in (("Previous", "‹", "left"), ("Next", "›", "right")):
        node = add(f"Wagon{key}", pages,
                   f"position: absolute; {edge}: 2px; top: 1px; width: 32px; height: 17px;")
        control_symbol(f"Wagon{key}", node, caption)
    for index in range(CARGO_SLOTS):
        name = f"btm-cargo-icon-{index}"
        add(f"CargoIconKey{index}", keys, css=(name,))
        rules.append(f".btm-cargo-icon.{name} {{ left: {28 + index * 34}px; }}")
    for _, item_id, icon, _, _, raw_icon in goods:
        tile = add(f"CargoIcon_{item_id}", strip,
            "position: absolute; top: 0px; width: 34px; height: 49px;",
            css=("no-pickable", "btm-hidden", "btm-cargo-icon"))
        add(f"CargoTexture_{item_id}", tile,
            f"position: absolute; top: 2px; left: 3px; width: 28px; height: 28px; background-image: textureid({icon}); background-size: 100% 100%;")
        add(f"UnpackedTexture_{item_id}", tile,
            f"position: absolute; top: 2px; left: 3px; width: 28px; height: 28px; background-image: textureid({raw_icon}); background-size: 100% 100%;",
            css=("no-pickable", "btm-hidden"))
        add(f"CargoCount_{item_id}", tile,
            f"position: absolute; top: 28px; left: 0px; width: 100%; height: 21px; text-align: center; {text_size(QUANTITY_FONT_PX)}", " ")
    panel = add("List", panel, "position: absolute; left: 0px; top: 36px; bottom: 16px; width: 100%;")
    add("SearchBacking", panel, "position: absolute; left: 12px; right: 12px; top: 8px; height: 27px; background-color: #392e23; border-radius: 4px;")
    search_clip = add("SearchClip", panel,
                      "position: absolute; left: 18px; right: 43px; top: 8px; height: 27px; overflow: hidden;")
    search = add("Search", search_clip,
                 f"position: absolute; left: 0px; right: 0px; top: 0px; height: 27px; overflow: hidden; {text_size(RASTER_FONT_PX)}")
    search.update(copy.deepcopy(search_input))
    search.update(id="BtmNativeSearch", classes=["btm-text", "btm-role-search", "btm-font-15"],
                  attributes=[("placeholder", ""), ("placeholdercolor", "#c8b493"), ("maxlength", str(SEARCH_MAX_LENGTH))])
    add("SearchPlaceholder", panel,
        "position: absolute; left: 18px; right: 40px; top: 8px; height: 27px; line-height: 27px; color: #c8b493;",
        "Find a trade good")
    search_clear = add("SearchClear", panel, "position: absolute; right: 12px; top: 8px; width: 27px; height: 27px;",
                       css=("no-pickable", "btm-hidden"))
    control_symbol("SearchClear", search_clear, "×")
    action_style = "position: absolute; top: 41px; height: 24px; line-height: 24px; border-radius: 3px;"
    action_classes = ("no-pickable", "btm-role-window", "btm-font-15", "btm-locale-0")
    primary_fill = "#665038"
    primary_border = "border: 1px solid #866747;"
    bulk = (("Clear", "Clear all", "#392e23", "border: 1px solid #5d4935;"),
            ("SetAll", "Set all", primary_fill, primary_border))
    for key, label, color, border in bulk:
        add(key, panel, f"{action_style} background-color: {color}; {border}", label, css=action_classes)
    menu_button = add("FilterMenuButton", panel,
                      f"{action_style} width: 34px; background-color: #392e23; {primary_border}", css=action_classes)
    pixel_icon("FilterMenuIcon", menu_button,
               ("############", ".##########.", "..########..", "...######...", "....####....",
                ".....##.....", ".....##.....", ".....##.....", ".....##....."),
               anchor="left: 50%; top: 50%; translate-x: -50%; translate-y: -50%;")
    for language, font in enumerate(language_fonts):
        for size in FONT_SIZES:
            right = 12
            cls = f".btm-font-{size}.btm-locale-{language}"
            for key, label, _, _ in bulk:
                width = math.ceil(font.getlength(translations[label][language]) * size / RASTER_FONT_PX) + 18
                rules.append(f"#BtmNative{key}{cls} {{ right: {right}px; width: {width}px; }}")
                right += width + 8
            rules.append(f"#BtmNativeFilterMenuButton{cls} {{ right: {right}px; }}")
            if right + 46 > PANEL_MIN_WIDTH:
                raise ValueError(f"Bulk controls exceed the minimum panel width for language {language} at {size}px")
    table = add("GoodsTable", panel, "position: absolute; left: 0px; top: 74px; width: 100%; bottom: 0px;")
    add("Columns", table, "position: absolute; left: 0px; top: 0px; width: 100%; height: 28px; background-color: #413223;")
    add("HeadingGood", table, f"position: absolute; left: 12px; right: {PROFIT_COLUMN_RIGHT + PROFIT_COLUMN_WIDTH + 4}px; "
        "top: 0px; height: 27px; line-height: 27px;", "Trade good")
    for suffix, caption, right, color, _ in TRADE_COLUMNS:
        add(f"Heading{suffix}", table, f"position: absolute; top: 0px; height: 27px; line-height: 27px; text-align: center; color: {color};",
            caption, css=("no-pickable", "font-text-minor-white", f"btm-action-heading-{suffix.lower()}", "btm-table-width-0"))
    add("HeadingProfit", table,
        "position: absolute; top: 0px; height: 27px; line-height: 27px; white-space: nowrap; overflow: hidden; text-align: left;",
        "Max Profit", css=("no-pickable", "font-text-minor-white", "btm-profit-heading", "btm-table-width-0"))
    for index, (_, texture, right) in enumerate(STOCK_COLUMNS):
        heading = add(f"StockHeading{index}", table,
                      "position: absolute; top: 0px; height: 28px; border-radius: 3px;",
                      css=("no-pickable", "btm-stock-heading", f"btm-stock-heading-{index}", "btm-table-width-0"))
        stock_icon(f"StockHeadingIcon{index}", heading, texture,
                   "left: 50%; translate-x: -50%; top: 2px;",
                   css=("no-pickable", "btm-stock-filter-icon"))
    body = add("Rows", table, f"position: absolute; left: 0px; right: {ROW_BODY_INSET}px; top: 28px; bottom: 0px; display: flex; flex-direction: column; overflow: hidden;")
    add("Empty", table, "position: absolute; left: 12px; right: 12px; top: 36px; height: 24px;",
        "No matching trade goods", css=("no-pickable", "font-text-minor-white", "btm-hidden"))
    track = add("Track", table, "position: absolute; right: 3px; width: 7px; top: 28px; bottom: 0px; background-color: #392e23;")
    thumb_range = add("ThumbRange", track, "position: absolute; width: 100%; top: 0px; bottom: 30px;")
    add("Thumb", thumb_range, "position: absolute; width: 100%; top: 0px; height: 30px; background-color: #b7894e;")

    for axis, prop, count, origin, step, unit in GEOMETRY:
        target = "Thumb" if axis == "Scroll" else "Panel"
        for index in range(count):
            css_class = f"btm-{axis.lower()}-{index}"
            add(f"Key{axis}{index}", keys, css=(css_class,))
            rules.append(f"#BtmNative{target}.{css_class} {{ {prop}: {origin + index * step:.8g}{unit}; }}")
            if axis in ("X", "Y"):
                rules.append(f".btm-price-anchor.{css_class} {{ translate-{axis.lower()}: {index * step:.8g}%; }}")
                rules.append(f"#BtmNativeSettings.{css_class} {{ {prop}: {index * step:.8g}%; }}")
                rules.append(f"#BtmNativeTooltip.{css_class} {{ {prop}: {index * step:.8g}%; }}")

    for name, color in (("Gold", "#f7cf68"), ("Silver", "#dce4eb"), ("Bronze", "#ce9669")):
        css = f"btm-price-{name.lower()}"
        add(f"Price{name}Key", keys, css=(css,))
        rules.append(f".btm-medal-part.{css} {{ background-color: {color}; }}")
    ranks = ((".#.", "##.", ".#.", ".#.", "###"),
             ("###", "..#", "###", "#..", "###"),
             ("###", "..#", ".##", "..#", "###"))
    for size in range(PRICE_WIDTHS):
        css = f"btm-label-width-{size}"
        add(f"PriceWidthKey{size}", keys, css=(css,))
        rules.append(f".btm-price-label.{css} {{ width: {PRICE_BLOCK_INSET + PRICE_WIDTH_STEP * size}px; }}")
        rules.append(f".btm-price-label.{css}.btm-price-compact {{ width: {PRICE_BLOCK_INSET + PRICE_WIDTH_STEP * size - PRICE_MEDAL_GUTTER}px; }}")
    digit_widths = {size: [math.ceil(measure(digit, size)) for digit in "0123456789"] for size in FONT_SIZES}
    max_amount_units = math.ceil((19 * max(max(advances) for advances in digit_widths.values()) + PRICE_TEXT_INSET) / PRICE_WIDTH_STEP)
    if max_amount_units >= AMOUNT_WIDTHS:
        raise ValueError("Maximum price does not fit the amount column")
    for size, advances in digit_widths.items():
        for digit, advance in enumerate(advances):
            add(f"PriceDigitAdvance{size}_{digit}_{advance}", keys)
    for units in range(1, AMOUNT_WIDTHS):
        css = f"btm-amount-width-{units}"
        add(f"PriceAmountWidthKey{units}", keys, css=(css,))
        rules.append(f".btm-price-amount.{css} {{ width: {PRICE_WIDTH_STEP * units}px; }}")
    max_unit_width = math.ceil((10 * max(map(max, digit_widths.values())) + UNIT_ICON_SPACE + UNIT_COLUMN_GAP +
                                PRICE_TEXT_INSET) / PRICE_WIDTH_STEP)
    if max_unit_width >= UNIT_WIDTHS:
        raise ValueError("Maximum trade quantity does not fit the quantity column")
    for units in range(1, UNIT_WIDTHS):
        css = f"btm-unit-width-{units}"
        pixels = PRICE_WIDTH_STEP * units
        add(f"PriceUnitWidthKey{units}", keys, css=(css,))
        rules.append(f".btm-price-units.{css} {{ width: {max(0, pixels - UNIT_ICON_SPACE)}px; }}")
        for key, offset in (("amount", CURRENCY_ICON_SPACE), ("currency", 0)):
            rules.append(f".btm-price-{key}.{css} {{ right: {PRICE_AMOUNT_RIGHT + offset + pixels}px; }}")
            rules.append(f".btm-price-{key}.{css}.btm-price-compact {{ right: {PRICE_AMOUNT_RIGHT + offset + pixels - PRICE_MEDAL_GUTTER}px; }}")
    for store, offers in stores.items():
        anchor = add(f"PriceAnchor_{store}", map_labels,
                     "position: absolute; left: 0px; top: 0px; width: 100%; height: 100%; transform-origin: 0% 0%;",
                     css=("no-pickable", "btm-price-anchor"))
        filter_button = add(f"PostFilter_{store}", anchor,
                            f"position: absolute; left: 0px; top: 0px; width: {POST_FILTER_WIDTH}px; height: {POST_FILTER_HEIGHT}px; "
                            "background-color: #443528ec; border: 1px solid #ad8863; border-radius: 3px;",
                            css=("no-pickable", "btm-hidden"))
        pixel_icon(f"PostFilterIcon_{store}", filter_button,
                   ("########", ".######.", "..####..", "...##...", "...##...", "...##..."),
                   anchor="left: 50%; top: 50%; translate-x: -50%; translate-y: -50%;")
        marker = add(f"PricePost_{store}", anchor,
                     f"position: absolute; left: 0px; top: {POST_FILTER_HEIGHT + POST_FILTER_GAP}px;",
                     css=("no-pickable", "btm-price-label", "btm-hidden"))
        for side in ("Sell", "Buy"):
            for name, item_id, icon, sides, _, _ in goods:
                if (item_id, side) not in offers:
                    continue
                prefix = f"PriceRow_{store}_{item_id}_{side}"
                line = add(prefix, marker, "position: relative; flex-shrink: 0; width: 100%;",
                           css=("no-pickable", "btm-hidden", "btm-price-row"))
                add(prefix + "RouteIcon", line,
                    "position: absolute; width: 18px; height: 18px; "
                    "background-image: textureid(cd_worldmap_trade_icon_purchase); background-size: 100% 100%; "
                    f"background-color: {BUY_COLOR if side == 'Buy' else SELL_COLOR}; background-blend-mode: multiply;",
                    css=("no-pickable", "btm-price-route-icon", "btm-hidden"))
                content = add(prefix + "Content", line, "position: absolute; left: 0px; top: 0px; height: 100%;",
                              css=("no-pickable", "btm-price-content"))
                add(prefix + "Icon", content,
                    f"position: absolute; left: 5px; width: 16px; height: 16px; background-image: textureid({icon}); background-size: 100% 100%;",
                    css=("no-pickable", "btm-price-icon"))
                color = BUY_COLOR if side == "Buy" else SELL_COLOR
                price_text_style = f"color: {color}; white-space: nowrap; text-stroke: 1px #181818;"
                add(prefix + "Name", content,
                    f"position: absolute; top: 0px; left: {PRICE_NAME_LEFT}px; right: 0px; {price_text_style}",
                    name, css=("no-pickable", "font-text-minor-white", "btm-font-price"))
                add(prefix + "Amount", content,
                    f"position: absolute; top: 0px; text-align: right; {price_text_style}",
                    " ", css=("no-pickable", "font-text-minor-white", "btm-price-amount", "btm-font-price"))
                add(prefix + "Units", content,
                    "position: absolute; top: 0px; text-align: right; "
                    "color: #f2dfc5; white-space: nowrap; text-stroke: 1px #181818;",
                    " ", css=("no-pickable", "font-text-minor-white", "btm-price-units", "btm-font-price", "btm-hidden"))
                add(prefix + "Currency", content,
                    "position: absolute; background-image: textureid(cd_icon_common_mercenary_money_camp); background-size: 100% 100%;",
                    css=("no-pickable", "btm-price-currency"))
                add(prefix + "UnitIcon", content,
                    "position: absolute; background-image: textureid(cd_icon_common_instock_item); background-size: 100% 100%;",
                    css=("no-pickable", "btm-price-value-icon", "btm-price-unit-icon", "btm-hidden"))
                medal = add(prefix + "Medal", content, "position: absolute; right: 5px; width: 14px; height: 16px;",
                            css=("no-pickable", "btm-hidden", "btm-price-medal"))
                for index, (left, top, width, height) in enumerate(
                        ((3, 9, 8, 4), (2, 13, 4, 2), (8, 13, 4, 2), (2, 15, 2, 1), (10, 15, 2, 1))):
                    add(prefix + f"Ribbon{index}", medal,
                        f"position: absolute; left: {left}px; top: {top}px; width: {width}px; height: {height}px;",
                        css=("no-pickable", "btm-medal-part"))
                add(prefix + "Disc", medal, "position: absolute; left: 1px; top: 0px; width: 12px; height: 12px; border-radius: 50%; border: 1px solid #513720;",
                    css=("no-pickable", "btm-medal-part"))
                for rank, pixels in enumerate(ranks, start=1):
                    rank_id = prefix + f"Rank{rank}"
                    rank_widget = add(rank_id, medal, "position: absolute; left: 6.5px; top: 4.5px; width: 3px; height: 5px;",
                                      css=("no-pickable", "btm-hidden"))
                    for y, line_pixels in enumerate(pixels):
                        for run in re.finditer(r"#+", line_pixels):
                            add(f"{rank_id}_{y}_{run.start()}", rank_widget,
                                f"position: absolute; left: {run.start()}px; top: {y}px; height: 1px; width: {len(run[0])}px; background-color: #301e13;",
                                css=("no-pickable", "btm-hidden"))

    for index, (name, item_id, icon, sides, _, _) in enumerate(goods):
        row = add(f"Row_{item_id}", body,
                  "position: relative; width: 100%; height: 35px; flex-shrink: 0;",
                  css=("no-pickable", "btm-goods-row", *(("btm-row-light",) if index % 2 else ()),
                       *(("btm-hidden",) if index >= 7 else ())))
        add(f"Icon{index}", row, f"position: absolute; left: 7px; top: 3px; width: 29px; height: 29px; background-image: textureid({icon}); background-size: 100% 100%;")
        name_cell = add(f"NameCell_{item_id}", row,
                        "position: absolute; left: 43px; top: 3px; height: 29px; overflow: hidden;",
                        css=("no-pickable", "btm-table-name", "btm-table-width-0"))
        add(f"Name{index}", name_cell,
            "position: absolute; left: 0px; top: 0px; width: 640px; height: 29px; line-height: 29px; white-space: nowrap;",
            name)
        add(f"Profit_{item_id}", row,
            f"position: absolute; top: 4px; height: 27px; line-height: 27px; text-align: center; border-radius: 3px; "
            f"color: #f3dcc1; overflow: hidden; {text_size(13)}", "0",
            css=("no-pickable", "font-text-minor-white", "btm-profit", "btm-hidden", "btm-table-width-0"))
        for source, (_, _, right) in enumerate(STOCK_COLUMNS):
            add(f"StockAmount{source}_{item_id}", row,
                f"position: absolute; top: 3px; height: 29px; line-height: 29px; "
                f"text-align: center; color: #f3dcc1; {text_size(13)}", "0",
                css=("no-pickable", "font-text-minor-white", "btm-hidden", f"btm-stock-value-{source}", "btm-table-width-0"))
        for suffix, _, heading_right, color, background in TRADE_COLUMNS:
            control = f"Filter_{item_id}_{suffix}"
            box = add(control, row, "position: absolute; top: 6px; width: 22px; height: 22px;",
                      css=("no-pickable", f"btm-action-cell-{suffix.lower()}", "btm-table-width-0"))
            rounded_square(f"{control}_Rim", box, 0, 22, color)
            rounded_square(f"{control}_Well", box, 1, 20, background)
            mark = add(f"{control}_Indicator", box,
                       "position: absolute; left: 5px; top: 5px; width: 12px; height: 12px;",
                       css=("no-pickable", "btm-hidden"))
            rounded_square(f"{control}_Mark", mark, 0, 12, color)
            disabled = add(f"{control}_Disabled", box,
                           "position: absolute; left: 0px; top: 0px; width: 22px; height: 22px;",
                           css=("no-pickable", "btm-hidden") if suffix in sides else ("no-pickable",))
            rounded_square(f"{control}_DisabledRim", disabled, 0, 22, "#81786c")
            rounded_square(f"{control}_DisabledWell", disabled, 1, 20, "#514b43")
    menu = add("FilterMenu", panel,
               "position: absolute; right: 12px; top: 72px; width: 285px; height: 233px;",
               css=("no-pickable", "btm-dropdown", "btm-hidden"))
    add("FilterMenuTitle", menu, "position: absolute; left: 13px; top: 8px; color: #f3d5a8;", "List filters")
    add("FilterMenuDivider", menu, "position: absolute; left: 10px; right: 10px; top: 31px; height: 1px; background-color: #8b6a48;")
    add("FilterMenuCargoDivider", menu, "position: absolute; left: 10px; right: 10px; top: 115px; height: 1px; background-color: #6f563d;")
    options = ("Show selected", "Hide Unavailable", "Both Ways Only", *(label for label, _, _ in STOCK_COLUMNS))
    for index, label in enumerate(options):
        top = 36 + index * 27 + (4 if index >= 3 else 0)
        option = add(f"FilterMenuOption{index}", menu,
                     f"position: absolute; left: 6px; right: 6px; top: {top}px; height: 25px; border-radius: 3px;",
                     css=("no-pickable", "btm-menu-row"))
        menu_indicator(f"FilterMenuIndicator{index}", option, 9)
        add(f"FilterMenuCaption{index}", option,
            "position: absolute; left: 24px; right: 7px; top: 0px; height: 25px; line-height: 25px;", label,
            css=("no-pickable", "font-text-minor-white", "btm-scale-left", "btm-font-15"))

    document.data["inline_style"] += "\n" + "\n".join(rules) + "\n"
    return bindings


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", type=Path, required=True)
    parser.add_argument("--cdmw", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--pid", type=int)
    source.add_argument("--catalog-layout", type=Path)
    source.add_argument("--catalog-json", type=Path)
    args = parser.parse_args()
    sys.path.insert(0, str(args.cdmw.resolve(strict=True)))

    from cdmw.core.archive_extraction import read_archive_entry_data
    from cdmw.core.archive_format import parse_archive_pamt
    from cdmw.core.atomic_file import atomic_binary_writer
    from cdmw.core.uibinary_codec import decode_uibinary, encode_uibinary, iter_nodes

    archive = {entry.path: entry for entry in parse_archive_pamt(args.game / "0012" / "0.pamt")}
    raw = read_archive_entry_data(archive[MAP_PATH])[0]
    if hashlib.sha256(raw).hexdigest() != MAP_SHA256:
        raise ValueError("Unverified world map layout")
    document = decode_uibinary(raw)
    if encode_uibinary(document) != raw:
        raise ValueError("The original map layout failed byte-for-byte round trip")
    if args.pid is not None:
        from probe_native_trade_ui import read_trade_catalog

        sides, stores = read_trade_catalog(args.pid)
    elif args.catalog_layout is not None:
        with zipfile.ZipFile(args.catalog_layout) as package:
            path, = (name for name in package.namelist() if name.endswith(f"/files/{MAP_PATH}"))
            layout = decode_uibinary(package.read(path))
        sides = {}
        stores = {}
        for _, node in iter_nodes(layout):
            parts = node["id"].split("_")
            if len(parts) == 3 and parts[0] == "BtmNativeFilter" and parts[2] in {"Buy", "Sell"}:
                sides.setdefault(int(parts[1]), set()).add(parts[2])
            if len(parts) == 4 and parts[0] == "BtmNativePriceRow" and parts[3] in {"Buy", "Sell"}:
                stores.setdefault(int(parts[1]), set()).add((int(parts[2]), parts[3]))
        if not sides or not stores:
            raise ValueError("The reference layout has no trade controls or price rows")
    else:
        catalog = json.loads(args.catalog_json.read_text(encoding="utf-8"))
        if catalog["map_sha256"] != MAP_SHA256:
            raise ValueError("The trade catalog does not match the world map layout")
        sides = {}
        stores = {}
        for store, offers in catalog["stores"]:
            if not isinstance(store, int) or store < 0 or store in stores or not offers:
                raise ValueError(f"Invalid trade catalog store: {store!r}")
            rows = set()
            for item, side in offers:
                if not isinstance(item, int) or item <= 0 or side not in ("Sell", "Buy") or (item, side) in rows:
                    raise ValueError(f"Invalid trade catalog offer: {(item, side)!r}")
                rows.add((item, side))
                sides.setdefault(item, set()).add(side)
            stores[store] = rows
        if not stores:
            raise ValueError("The trade catalog is empty")
    goods = catalog_rows(args.game, args.cdmw, read_archive_entry_data, parse_archive_pamt, sides)
    editor = decode_uibinary(read_archive_entry_data(archive[EDITOR_PATH])[0])
    search_input, = (node for path, node in iter_nodes(editor)
                     if path == ("component", 33, 0) and node["id"] == "SearchInput" and node["kind"] == 3)
    from PIL import ImageFont

    regular_font = read_archive_entry_data(archive["ui/fonts/basefont.ttf"])[0]
    english_font = read_archive_entry_data(archive["ui/fonts/basefont_eng.ttf"])[0]
    fonts = (ImageFont.truetype(BytesIO(regular_font), RASTER_FONT_PX),
             ImageFont.truetype(BytesIO(regular_font), RASTER_FONT_PX + 1),
             ImageFont.truetype(BytesIO(english_font), RASTER_FONT_PX))
    translations = {}
    for line in Path(__file__).with_name("trade_locale.tsv").read_text(encoding="utf-8-sig").splitlines():
        keys = line.split("\t")
        if len(keys) != len(LANGUAGES) or not all(keys) or keys[0] in translations:
            raise ValueError(f"Invalid translation row: {line!r}")
        translations[keys[0]] = keys
    language_fonts = [ImageFont.truetype(BytesIO(read_archive_entry_data(
        archive[f"ui/fonts/basefont_{language}.ttf"])[0]), RASTER_FONT_PX) for language in LANGUAGES]
    bindings = add_panel(document, iter_nodes, goods, stores, search_input, fonts, translations, language_fonts)
    names_by_language = [read_item_localization(args.game, args.cdmw, language) for language in LANGUAGES]
    lines = ["BTM_LOCALE_4"]
    lines.extend("\t".join(("T", *texts)) for texts in translations.values())
    lines.extend("\t".join(("W", node, key)) for node, key in sorted(bindings.items()))
    for _, item, _, _, raw_item, _ in goods:
        fields = ["I", str(item)]
        for index, names in enumerate(names_by_language):
            name = " ".join(names[item].split())
            if index == 0:
                name = name.removeprefix("Packaged ")
            if not name:
                raise ValueError(f"Empty item localization {item} {LANGUAGES[index]}")
            widths = [math.ceil((language_fonts[index].getlength(name) * size / RASTER_FONT_PX + PRICE_TEXT_INSET) / PRICE_WIDTH_STEP)
                      for size in FONT_SIZES]
            if max(widths) + AMOUNT_WIDTHS + UNIT_WIDTHS + PRICE_ROUTE_GUTTER // PRICE_WIDTH_STEP >= PRICE_WIDTHS:
                raise ValueError(f"Trade name exceeds label width: {name!r}")
            fields.extend((name, ",".join(map(str, widths))))
        lines.append("\t".join(fields))
        raw_names = (" ".join(names[raw_item].split()) for names in names_by_language)
        lines.append("\t".join(("U", str(raw_item), str(item), *raw_names)))
    cursor = read_archive_entry_data(archive[CURSOR_PATH])[0]
    if hashlib.sha256(cursor).hexdigest() != CURSOR_SHA256:
        raise ValueError("Unverified native game cursor")
    ids = [node["id"] for _, node in iter_nodes(document) if node["id"].startswith("BtmNative")]
    if len(ids) != len(set(ids)):
        raise ValueError("Duplicate native control ID in the generated layout")
    payload = encode_uibinary(document)
    if decode_uibinary(payload).data != document.data:
        raise ValueError("The trade map layout failed round trip")
    metadata = dict(title=PACKAGE, version=VERSION, author="Better Trade Map",
                    description="Trade prices, cargo counts and buy/sell filters on the world map.")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with atomic_binary_writer(args.output) as stream:
        with zipfile.ZipFile(stream, "w", compression=zipfile.ZIP_DEFLATED) as package:
            package.writestr(f"{PACKAGE}/modinfo.json", json.dumps(metadata, indent=2) + "\n")
            package.writestr(f"{PACKAGE}/files/{MAP_PATH}", payload)
            for path in FONT_CONFIGS:
                data = read_archive_entry_data(archive[path])[0]
                original, = (line for line in data.splitlines() if b'<Font name="Basefont"' in line)
                extra = b"\r\n".join(
                    f'        <Font name="BtmLocale{index}" type="ttf" filename="UI/fonts/basefont_{language}.ttf" facePoolCount="8" />'.encode("ascii")
                    for index, language in enumerate(LANGUAGES))
                package.writestr(f"{PACKAGE}/files/{path}", data.replace(original, original + b"\r\n" + extra, 1))
    with atomic_binary_writer(args.output.with_name("BetterTradeMapLocale.tsv")) as stream:
        stream.write(("\n".join(lines) + "\n").encode("utf-8"))
    with atomic_binary_writer(args.output.with_name("BetterTradeMapCursor.ani")) as stream:
        stream.write(cursor)
    print(args.output.resolve())


if __name__ == "__main__":
    main()
