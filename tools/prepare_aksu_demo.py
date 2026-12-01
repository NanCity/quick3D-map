"""校验并整理阿克苏与南京演示所需的公开数据，不携带本机路径。"""

import argparse
import filecmp
import hashlib
import json
from pathlib import Path
import shutil
import sqlite3


def write_if_changed(path: Path, content: str) -> None:
    if not path.exists() or path.read_text(encoding="utf-8") != content:
        path.write_text(content, encoding="utf-8")


def prepare(source: Path, output: Path, city: str) -> None:
    source = source.resolve(strict=True)
    output = output.resolve()
    if output == source or source in output.parents or output in source.parents:
        raise ValueError("输出目录必须独立于原始数据目录")
    manifest = json.loads((source / "features.mvt.json").read_text(encoding="utf-8"))
    metadata = json.loads((source / ("metadata.json" if city == "aksu" else "summary.json")).read_text(encoding="utf-8"))
    correct_city = metadata.get("key") == "county-2748928" if city == "aksu" else metadata.get("city") == "nanjing"
    if manifest.get("format") != "mapviewer-mvt-pack-v1" or not correct_city:
        raise ValueError("演示只接受指定城市的完整 MVT 数据")
    for name, size_key in [("features.mvt.sqlite", "index_bytes"), ("features.mvtpack", "pack_bytes")]:
        if (source / name).stat().st_size != manifest[size_key]:
            raise ValueError(f"{name} 文件大小不符，需先取得真实的 Git LFS 文件")
    digest = hashlib.sha256((source / "features.mvtpack").read_bytes()).hexdigest()
    if digest != manifest["pack_sha256"]:
        raise ValueError(f"{city} 地图数据包 SHA-256 校验失败")
    # 只读打开源索引，确保发布的文件不是 LFS 指针或损坏的 SQLite。
    with sqlite3.connect((source / "features.mvt.sqlite").as_uri() + "?mode=ro", uri=True) as database:
        if database.execute("PRAGMA quick_check").fetchone()[0] != "ok":
            raise ValueError(f"{city} 地图索引校验失败")
    output.mkdir(parents=True, exist_ok=True)
    for name in ["features.mvt.sqlite", "features.mvtpack"]:
        # 保持未变文件的时间戳，修改网页样式时不重复链接整个 WASM 数据包。
        if not (output / name).exists() or not filecmp.cmp(source / name, output / name, shallow=False):
            shutil.copyfile(source / name, output / name)
    public_manifest = {key: value for key, value in manifest.items() if key not in {"source", "elapsed_seconds"}}
    write_if_changed(output / "features.mvt.json", json.dumps(public_manifest, ensure_ascii=False, indent=2) + "\n")
    info = {key: metadata[key] for key in ["license", "counts", "building_height_quality"]}
    info.update(key=city, name="阿克苏市" if city == "aksu" else "南京市",
                center=[80.2581875, 41.1686701] if city == "aksu" else [118.7841, 32.0417])
    info["attribution"] = "© OpenStreetMap contributors"
    info["source_url"] = "https://www.openstreetmap.org/copyright"
    write_if_changed(output / "city.json", json.dumps(info, ensure_ascii=False, indent=2) + "\n")
    write_if_changed(output / "ATTRIBUTION.txt",
        "© OpenStreetMap contributors\nhttps://www.openstreetmap.org/copyright\n"
        "Data: Open Database License 1.0 (ODbL-1.0).\n"
        "Flat terrain. Missing building heights are estimated.\n")
    print(f"Prepared {city} city data: {manifest['features']} features, {manifest['index_bytes'] + manifest['pack_bytes']:,} bytes")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--nanjing-source", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    prepare(args.source, args.output / "aksu", "aksu")
    prepare(args.nanjing_source, args.output / "nanjing", "nanjing")
