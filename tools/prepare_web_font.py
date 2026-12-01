"""从 Noto 开源字体生成网页界面和离线地图名称使用的字形子集。"""

import argparse
import json
from pathlib import Path
import sqlite3
from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--font", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--family", default="City Demo SC")
    parser.add_argument("--postscript-name", default="CityDemoSC-Regular")
    parser.add_argument("--city-index", type=Path, action="append")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    text = "".join(path.read_text(encoding="utf-8") for directory in ["src", "qml", "web"]
                   for path in (root / directory).rglob("*") if path.suffix in {".cc", ".h", ".qml", ".html", ".js"})
    indices = args.city_index or [root / "exports/china-city-data/databases/county-2748928/features.mvt.sqlite",
                                 root / "exports/full-city-data/nanjing/features.mvt.sqlite"]
    characters = set(map(ord, text))
    for index in indices:
        # 字体还需包含离线库里的真实地名，不能只收集界面文案中的汉字。
        database = sqlite3.connect(index.resolve(strict=True).as_uri() + "?mode=ro", uri=True)
        try:
            for (raw,) in database.execute("SELECT search_json FROM features WHERE layer IN ('buildings','roads','green_areas')"):
                for name in json.loads(raw).get("properties", {}).values():
                    if isinstance(name, str):
                        characters.update(map(ord, name))
        finally:
            database.close()
    font = TTFont(args.font)
    if "fvar" in font:
        axes = {axis.axisTag: 400 if axis.axisTag == "wght" else axis.defaultValue for axis in font["fvar"].axes}
        font = instantiateVariableFont(font, axes, inplace=True)
    options = subset.Options()
    options.name_IDs = ["*"]
    options.name_legacy = True
    options.name_languages = ["*"]
    glyphs = subset.Subsetter(options=options)
    glyphs.populate(unicodes=characters | set(range(32, 127))
                    | set(range(0x3000, 0x3040)) | set(range(0xFF00, 0xFFF0)))
    glyphs.subset(font)
    # 修改字体族名，明确这是面向本演示裁剪过的字体，保留版权与 OFL 声明。
    for name in font["name"].names:
        if name.nameID in {1, 4, 6, 16}:
            value = args.postscript_name if name.nameID == 6 else args.family
            name.string = value.encode(name.getEncoding())
    args.output.parent.mkdir(parents=True, exist_ok=True)
    font.save(args.output)
    print(f"Prepared web font: {args.output.stat().st_size:,} bytes")
