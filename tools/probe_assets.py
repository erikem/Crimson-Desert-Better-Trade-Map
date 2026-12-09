"""Verify a trade item and a trading-post identifier in the installed archives."""

import argparse
from io import BytesIO
import json
import struct
import sys
from pathlib import Path


TABLE_PATH = "gamedata/binarystaticinfo__/bin"
ITEM_NAME_KEY_OFFSET = 163
ITEM_ICON_KEY_OFFSET = 252
ENGLISH_ITEM_NAMES = "gamedata/stringtable/binary__/eng/item.paloc"
ITEM_LANGUAGE_ARCHIVES = {
    "eng": "0020",
    "zho-cn": "0032",
    "kor": "0019",
    "rus": "0022",
    "ger": "0027",
    "spa-es": "0024",
    "por-br": "0030",
    "fre": "0026",
}
ITEM_ID = 1001738
STORE_ID = 5503


def read_trade_icons(game, item_ids):
    from cdmw.core.archive_extraction import read_archive_entry_data
    from cdmw.core.archive_format import parse_archive_pamt
    from cdmw.core.stringinfo_table import parse_stringinfo
    from cdmw.core.structured_binary_editor import parse_pabgh_table
    from PIL import Image

    static = {entry.path: entry for entry in parse_archive_pamt(game / "0008" / "0.pamt")}
    item_header, _, _ = read_archive_entry_data(static[f"{TABLE_PATH}/iteminfo.staticinfoheader"])
    item_body, _, _ = read_archive_entry_data(static[f"{TABLE_PATH}/iteminfo.staticinfobody"])
    string_header, _, _ = read_archive_entry_data(static[f"{TABLE_PATH}/stringinfo.staticinfoheader"])
    string_body, _, _ = read_archive_entry_data(static[f"{TABLE_PATH}/stringinfo.staticinfobody"])
    strings = {row.key: row.text for row in parse_stringinfo(string_body, string_header)}
    wanted = set(item_ids.values())
    items = {
        row.row_id: row for row in parse_pabgh_table(item_header, payload=item_body).rows
        if row.row_id in wanted
    }
    icons = {
        entry.path.casefold(): entry for entry in parse_archive_pamt(game / "0012" / "0.pamt")
        if entry.path.startswith("ui/texture/icon/") and entry.path.endswith(".dds")
    }
    images_by_icon = {}
    images = {}
    for item, item_id in item_ids.items():
        row = items[item_id]
        key, = struct.unpack_from("<I", item_body, row.offset + ITEM_ICON_KEY_OFFSET)
        icon = strings[key].casefold()
        if icon not in images_by_icon:
            data, _, _ = read_archive_entry_data(icons[f"ui/texture/icon/{icon}.dds"])
            with Image.open(BytesIO(data)) as original:
                image = original.convert("RGBA")
            image.thumbnail((40, 40), Image.Resampling.LANCZOS)
            images_by_icon[icon] = image
        images[item] = images_by_icon[icon]
    return images


def read_item_names(game, cdmw):
    return {item: text.removeprefix("Packaged ") for item, text in read_item_localization(game, cdmw).items()}


def read_item_localization(game, cdmw, language="eng"):
    sys.path.insert(0, str(cdmw.resolve(strict=True)))
    from cdmw.core.archive_extraction import read_archive_entry_data
    from cdmw.core.archive_format import parse_archive_pamt
    from cdmw.core.paloc_format import parse_paloc
    from cdmw.core.structured_binary_editor import parse_pabgh_table

    entries = {entry.path: entry for entry in parse_archive_pamt(game / "0008" / "0.pamt")}
    header, _, _ = read_archive_entry_data(entries[f"{TABLE_PATH}/iteminfo.staticinfoheader"])
    body, _, _ = read_archive_entry_data(entries[f"{TABLE_PATH}/iteminfo.staticinfobody"])
    localization_path = f"gamedata/stringtable/binary__/{language}/item.paloc"
    localization, = (entry for entry in parse_archive_pamt(game / ITEM_LANGUAGE_ARCHIVES[language] / "0.pamt")
                     if entry.path == localization_path)
    localized, _, _ = read_archive_entry_data(localization)
    text = {int(entry.key): entry.text for entry in parse_paloc(localized, name=localization.path).entries}
    names = {}
    for row in parse_pabgh_table(header, payload=body).rows:
        if row.size < ITEM_NAME_KEY_OFFSET + 8:
            continue
        key, = struct.unpack_from("<Q", body, row.offset + ITEM_NAME_KEY_OFFSET)
        if key in text:
            names[row.row_id] = text[key]
    return names


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", type=Path, required=True, help="Crimson Desert installation directory")
    parser.add_argument("--cdmw", type=Path, required=True, help="CDMW-Full source checkout")
    args = parser.parse_args()
    sys.path.insert(0, str(args.cdmw.resolve(strict=True)))

    from cdmw.core.archive_extraction import read_archive_entry_data
    from cdmw.core.archive_format import parse_archive_pamt
    from cdmw.core.paloc_format import parse_paloc
    from cdmw.core.structured_binary_editor import parse_pabgh_table

    asset_entries = {
        entry.path: entry for entry in parse_archive_pamt(args.game / "0008" / "0.pamt")
    }
    item_header, _, _ = read_archive_entry_data(asset_entries[f"{TABLE_PATH}/iteminfo.staticinfoheader"])
    item_body, _, _ = read_archive_entry_data(asset_entries[f"{TABLE_PATH}/iteminfo.staticinfobody"])
    store_header, _, _ = read_archive_entry_data(asset_entries[f"{TABLE_PATH}/storeinfo.staticinfoheader"])
    store_body, _, _ = read_archive_entry_data(asset_entries[f"{TABLE_PATH}/storeinfo.staticinfobody"])
    item, = (row for row in parse_pabgh_table(item_header, payload=item_body).rows if row.row_id == ITEM_ID)
    store, = (row for row in parse_pabgh_table(store_header, payload=store_body).rows if row.row_id == STORE_ID)

    item_row = item_body[item.offset:item.offset + item.size]
    store_row = store_body[store.offset:store.offset + store.size]
    item_references = store_row.count(struct.pack("<I", item.row_id))
    if item_references == 0:
        raise RuntimeError("ITEM_REFERENCE_MISSING_FROM_STORE_ROW")

    english_entries = parse_archive_pamt(args.game / "0020" / "0.pamt")
    localization, = (entry for entry in english_entries if entry.path == ENGLISH_ITEM_NAMES)
    english, _, _ = read_archive_entry_data(localization)
    name, = (
        entry for entry in parse_paloc(english, name=localization.path).entries
        if entry.text == "Packaged Black Pepper" and struct.pack("<Q", int(entry.key)) in item_row
    )

    print(json.dumps({
        "item_id": item.row_id,
        "item_key": item.string_key,
        "name_en": name.text,
        "localization_key": name.key,
        "store_id": store.row_id,
        "store_key": store.string_key,
        "item_references_in_static_store_row": item_references,
    }))


if __name__ == "__main__":
    main()
