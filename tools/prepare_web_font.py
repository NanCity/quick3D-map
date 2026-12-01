"""从 Noto Sans SC 开源字体生成网页实际使用的中文字形子集。"""

import argparse
from pathlib import Path
from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--font", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    text = "".join(path.read_text(encoding="utf-8") for directory in ["src", "qml", "web"]
                   for path in (root / directory).rglob("*") if path.suffix in {".cc", ".h", ".qml", ".html", ".js"})
    font = TTFont(args.font)
    if "fvar" in font:
        font = instantiateVariableFont(font, {"wght": 400}, inplace=True)
    options = subset.Options()
    options.name_IDs = ["*"]
    options.name_legacy = True
    options.name_languages = ["*"]
    glyphs = subset.Subsetter(options=options)
    glyphs.populate(unicodes=set(map(ord, text)) | set(range(32, 127))
                    | set(range(0x3000, 0x3040)) | set(range(0xFF00, 0xFFF0)))
    glyphs.subset(font)
    # 修改字体族名，明确这是面向本演示裁剪过的字体，保留版权与 OFL 声明。
    for name in font["name"].names:
        if name.nameID in {1, 4, 6, 16}:
            value = "CityDemoSC-Regular" if name.nameID == 6 else "City Demo SC"
            name.string = value.encode(name.getEncoding())
    args.output.parent.mkdir(parents=True, exist_ok=True)
    font.save(args.output)
    print(f"Prepared Chinese font: {args.output.stat().st_size:,} bytes")
