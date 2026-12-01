"""校验所有城市 MVT 包和索引；仅在全部通过后按明确选项删除旧城市库。"""

import argparse
from concurrent.futures import ProcessPoolExecutor, as_completed
import hashlib
import json
from pathlib import Path
import sqlite3
import struct
import time
import zlib


PROJECT = Path(__file__).resolve().parent.parent
ROOTS = ("exports/china-city-data/databases", "exports/geofabrik-city-data/databases", "exports/full-city-data")


def integer(data, position):
    value = 0
    for shift in range(0, 70, 7):
        if position >= len(data):
            break
        byte = data[position]
        position += 1
        if shift == 63 and byte > 1:
            break
        value |= (byte & 127) << shift
        if byte < 128:
            return value, position
    raise ValueError("MVT varint 无效")


def fields(data):
    data = memoryview(data)
    position = 0
    while position < len(data):
        key, position = integer(data, position)
        field, wire = key >> 3, key & 7
        if not field:
            raise ValueError("MVT 字段编号无效")
        if wire == 0:
            value, position = integer(data, position)
        else:
            if wire == 2:
                length, position = integer(data, position)
            elif wire in (1, 5):
                length = 8 if wire == 1 else 4
            else:
                raise ValueError("MVT wire 无效")
            value = data[position:position + length]
            position += length
            if len(value) != length:
                raise ValueError("MVT 消息截断")
        yield field, value


def audit(directory, wait_seconds=0):
    old = directory / "features.sqlite"
    index = directory / "features.mvt.sqlite"
    pack = directory / "features.mvtpack"
    manifest_path = directory / "features.mvt.json"
    deadline = time.monotonic() + wait_seconds
    while not manifest_path.is_file() and time.monotonic() < deadline:
        time.sleep(1)
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest["format"] != "mapviewer-mvt-pack-v1":
        raise ValueError("MVT 版本不支持")
    if index.stat().st_size != manifest["index_bytes"] or pack.stat().st_size != manifest["pack_bytes"]:
        raise ValueError("文件大小与清单不一致")
    if old.exists() and {"bytes": old.stat().st_size, "mtime_ns": old.stat().st_mtime_ns} != manifest["source"]:
        raise ValueError("源数据库在转换后发生变化")
    database = sqlite3.connect(index.as_uri() + "?mode=ro", uri=True)
    try:
        database.execute("PRAGMA query_only=ON")
        database.execute("PRAGMA mmap_size=268435456")
        info = dict(database.execute("SELECT key,value FROM mvt_info"))
        if info.get("format") != manifest["format"] or info.get("codec") != "qt-zlib":
            raise ValueError("索引格式或压缩协议无效")
        if database.execute("PRAGMA quick_check").fetchone()[0] != "ok":
            raise ValueError("MVT 索引完整性失败")
        if database.execute("PRAGMA foreign_key_check").fetchone():
            raise ValueError("MVT 索引外键失败")
        columns = {row[1] for row in database.execute("PRAGMA table_info(features)")}
        if "feature_json" in columns or not {"mvt_tile", "search_json"} <= columns:
            raise ValueError("目标不是仅含 MVT 索引的新格式")
        expected = {fid: (layer, tile) for fid, layer, tile in database.execute("SELECT fid,layer,mvt_tile FROM features")}
        count = len(expected)
        if count != manifest["features"] or database.execute("SELECT COUNT(*) FROM feature_bounds").fetchone()[0] != count:
            raise ValueError("要素或空间索引数量错误")
        if old.exists():
            source = sqlite3.connect(old.as_uri() + "?mode=ro", uri=True)
            try:
                source.execute("PRAGMA mmap_size=268435456")
                source_count = 0
                for fid, layer in source.execute("SELECT fid,layer FROM features"):
                    if fid not in expected or expected[fid][0] != layer:
                        raise ValueError("新旧要素编号或图层不一致")
                    source_count += 1
                if source_count != count:
                    raise ValueError("新旧要素总数不一致")
            finally:
                source.close()
        digest = hashlib.sha256()
        next_offset = 8
        tiles = 0
        with pack.open("rb") as stream:
            header = stream.read(8)
            if header != b"MVTMAP01":
                raise ValueError("封包头无效")
            digest.update(header)
            for tile, zoom, x, y, offset, length, raw_length, checksum in database.execute(
                    "SELECT tile_id,z,x,y,byte_offset,byte_length,raw_bytes,sha256 FROM mvt_tiles ORDER BY byte_offset"):
                if not 0 <= zoom <= 22 or not 0 <= x < 1 << zoom or not 0 <= y < 1 << zoom:
                    raise ValueError("瓦片坐标无效")
                if offset != next_offset or not 5 <= length <= 33 * 1024 * 1024 or not 0 < raw_length <= 32 * 1024 * 1024:
                    raise ValueError("分块偏移或大小无效")
                encoded = stream.read(length)
                if len(encoded) != length or hashlib.sha256(encoded).digest() != checksum:
                    raise ValueError("分块 SHA-256 失败")
                digest.update(encoded)
                decoder = zlib.decompressobj()
                raw = decoder.decompress(encoded[4:], raw_length + 1)
                if len(raw) != raw_length or not decoder.eof or decoder.unused_data or decoder.unconsumed_tail:
                    raise ValueError("分块解压长度无效")
                if struct.unpack(">I", encoded[:4])[0] != raw_length:
                    raise ValueError("分块长度前缀错误")
                for field, layer_data in fields(raw):
                    if field != 3:
                        continue
                    layer_fields = list(fields(layer_data))
                    name = next(bytes(value).decode("utf-8") for key, value in layer_fields if key == 1)
                    if next(value for key, value in layer_fields if key == 15) != 2:
                        raise ValueError("MVT 图层版本无效")
                    extent = next(value for key, value in layer_fields if key == 5)
                    if not 0 < extent <= 1 << 24:
                        raise ValueError("MVT extent 无效")
                    for key, feature_data in layer_fields:
                        if key != 2:
                            continue
                        feature = dict(fields(feature_data))
                        if feature.get(3) not in (1, 2, 3) or not feature.get(4):
                            raise ValueError("MVT 几何类型或命令缺失")
                        if expected.pop(feature.get(1), None) != (name, tile):
                            raise ValueError("MVT 内容与要素索引不匹配或编号重复")
                next_offset += length
                tiles += 1
            if stream.read(1) or next_offset != pack.stat().st_size:
                raise ValueError("封包存在未索引数据")
        if expected or tiles != manifest["tiles"] or digest.hexdigest() != manifest["pack_sha256"]:
            raise ValueError("封包 SHA-256、分块数量或要素覆盖不一致")
        return {"directory": str(directory), "old": str(old), "source": manifest["source"], "features": count,
                "tiles": tiles, "index_bytes": index.stat().st_size, "pack_bytes": pack.stat().st_size,
                "pack_sha256": digest.hexdigest(), "old_present": old.exists()}
    finally:
        database.close()


def save(path, value):
    temporary = path.with_name(path.name + ".partial")
    temporary.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")
    temporary.replace(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--expected", type=int, help="可选的预期城市数，不再固定为历史 702 个入口")
    parser.add_argument("--root", action="append", type=Path, help="包含城市目录的根目录，可重复")
    parser.add_argument("--city", action="append", help="只校验指定城市编号，可重复")
    parser.add_argument("--report", type=Path, default=PROJECT / "exports/mvt-audit.json")
    parser.add_argument("--wait-seconds", type=int, default=0, help="审计尚在转换的城市时等待完成清单")
    parser.add_argument("--delete-old", action="store_true", help="全部校验通过后删除旧 features.sqlite")
    args = parser.parse_args()
    if not 1 <= args.workers <= 16:
        parser.error("--workers 必须在 1 到 16 之间")
    if not 0 <= args.wait_seconds <= 3600:
        parser.error("--wait-seconds 必须在 0 到 3600 之间")
    roots = args.root or [PROJECT / relative for relative in ROOTS]
    directories = sorted({path.resolve() for root in roots for path in root.glob("*")
                          if path.is_dir() and (not args.city or path.name in args.city)
                          and ((path / "features.sqlite").exists() or (path / "features.mvt.json").exists())})
    if not directories:
        parser.error("没有匹配的城市目录")
    if args.expected is not None and len(directories) != args.expected:
        parser.error(f"城市数量 {len(directories)} 与预期 {args.expected} 不一致")
    report = {"status": "verifying", "expected": args.expected, "verified": [], "failures": [], "deleted": []}
    destination = args.report.resolve()
    destination.parent.mkdir(parents=True, exist_ok=True)
    with ProcessPoolExecutor(max_workers=args.workers) as pool:
        jobs = {pool.submit(audit, directory, args.wait_seconds): directory for directory in directories}
        for position, job in enumerate(as_completed(jobs), 1):
            try:
                report["verified"].append(job.result())
            except Exception as error:
                report["failures"].append({"directory": str(jobs[job]), "error": str(error)})
                print("FAILED", jobs[job], str(error), flush=True)
            if position % 25 == 0 or position == len(jobs):
                print(f"AUDIT {position}/{len(jobs)} failures={len(report['failures'])}", flush=True)
    report["status"] = "failed" if report["failures"] else "verified"
    save(destination, report)
    if report["failures"]:
        raise SystemExit(1)
    if args.delete_old:
        with (destination.with_suffix(".deletions.jsonl")).open("a", encoding="utf-8") as events:
            for item in report["verified"]:
                source = Path(item["old"])
                # 只允许删除已核对城市目录里的固定旧库，绝不匹配新的 MVT 索引。
                source.resolve().relative_to(PROJECT)
                if source.name != "features.sqlite" or source.parent != Path(item["directory"]):
                    raise ValueError("旧库删除目标越界")
                if not source.exists():
                    continue
                if {"bytes": source.stat().st_size, "mtime_ns": source.stat().st_mtime_ns} != item["source"]:
                    raise ValueError("删除前源库身份发生变化")
                for suffix in ("-wal", "-journal"):
                    journal = source.with_name(source.name + suffix)
                    if journal.exists() and journal.stat().st_size:
                        raise ValueError("旧库仍有未完成事务，停止删除")
                source.unlink()
                report["deleted"].append(item["old"])
                events.write(json.dumps({"path": item["old"], "bytes": item["source"]["bytes"]}, ensure_ascii=False) + "\n")
                events.flush()
        report["status"] = "complete"
        report["deleted_bytes"] = sum(item["source"]["bytes"] for item in report["verified"] if item["old"] in report["deleted"])
        save(destination, report)
    print(json.dumps({"status": report["status"], "verified": len(report["verified"]),
                      "deleted": len(report["deleted"]), "deleted_bytes": report.get("deleted_bytes", 0)}), flush=True)


if __name__ == "__main__":
    main()
