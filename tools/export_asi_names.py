"""Extract local trade item names and icons for the native renderer."""

import argparse
from pathlib import Path
import struct
import sys

from probe_assets import TABLE_PATH, read_item_localization, read_trade_icons


def export_carriers(game, output):
    from cdmw.core.archive_extraction import read_archive_entry_data
    from cdmw.core.archive_format import parse_archive_pamt
    from cdmw.core.paloc_format import parse_paloc
    from cdmw.core.structured_binary_editor import parse_pabgh_table

    entries = {entry.path: entry for entry in parse_archive_pamt(game / "0008" / "0.pamt")}
    header = read_archive_entry_data(entries[f"{TABLE_PATH}/characterinfo.staticinfoheader"])[0]
    body = read_archive_entry_data(entries[f"{TABLE_PATH}/characterinfo.staticinfobody"])[0]
    rows = parse_pabgh_table(header, payload=body).rows
    localization, = (entry for entry in parse_archive_pamt(game / "0020" / "0.pamt")
                     if entry.path == "gamedata/stringtable/binary__/eng/character.paloc")
    names = {int(entry.key): entry.text for entry in
             parse_paloc(read_archive_entry_data(localization)[0], name=localization.path).entries}
    horses = {}
    wagons = {}
    for row in rows:
        if row.string_key.startswith(("Animal_Stefero_", "Riding_Wagon_")):
            key, = struct.unpack_from("<Q", body, row.offset + 328)
            if key in names:
                target = horses if row.string_key.startswith("Animal_Stefero_") else wagons
                target[row.row_id] = " ".join(names[key].split())
    if 32517 not in horses or 1000288 not in wagons:
        raise RuntimeError("TRADE_ASI_CARRIERS_UNVERIFIED")
    output.write_text("".join(f"{kind}\t{key}\t{values[key]}\n" for kind, values in (("H", horses), ("W", wagons))
                              for key in sorted(values)), encoding="utf-8", newline="\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", required=True, type=Path)
    parser.add_argument("--cdmw", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--names-only", action="store_true", help="Export the item and carrier catalogs only.")
    parser.add_argument("--carriers-only", action="store_true", help="Export the carrier catalog to --output.")
    args = parser.parse_args()
    if args.carriers_only:
        sys.path.insert(0, str(args.cdmw.resolve(strict=True)))
        export_carriers(args.game, args.output)
        return
    localization = read_item_localization(args.game, args.cdmw)
    lines = []
    for item, name in sorted(localization.items()):
        if name:
            normalized = " ".join(name.removeprefix("Packaged ").split())
            if normalized:
                lines.append(f"{item}\t{normalized}\n")
    if not lines:
        raise RuntimeError("TRADE_ASI_NAMES_EMPTY")
    args.output.write_text("".join(lines), encoding="utf-8", newline="\n")
    export_carriers(args.game, args.output.with_name("BetterTradeMapCarriers.tsv"))
    if args.names_only:
        return
    packaged = {item: item for item, name in localization.items() if name.startswith("Packaged ")}
    icons = read_trade_icons(args.game, packaged)
    with args.output.with_name("BetterTradeMapIcons.bin").open("wb") as stream:
        stream.write(struct.pack("<4sI", b"BTI1", len(icons)))
        for item, icon in sorted(icons.items()):
            stream.write(struct.pack("<IHH", item, icon.width, icon.height))
            stream.write(icon.tobytes())


if __name__ == "__main__":
    main()
