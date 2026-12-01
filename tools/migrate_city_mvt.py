"""将已有城市 GeoJSON 库迁移为压缩 MVT 包与小型 SQLite 索引，不改写旧库。"""

import argparse
from concurrent.futures import ProcessPoolExecutor, as_completed
import hashlib
import json
import math
import os
from pathlib import Path
import sqlite3
import struct
import time
import zlib


PROJECT = Path(__file__).resolve().parents[1]
# 保持容器标识兼容，现有地图读取器依赖该版本值。
FORMAT = "mapviewer-mvt-pack-v1"
MAGIC = b"MVTMAP01"
ZOOM = 14
EXTENT = 65536
MAX_RAW_BYTES = 32 * 1024 * 1024
NAME_FIELDS = ("name:zh", "name:zh-Hans", "name", "official_name", "short_name", "alt_name")


def varint(value):
    if value < 0 or value > (1 << 64) - 1:
        raise ValueError("整数超出 protobuf uint64 范围")
    result = bytearray()
    while value >= 128:
        result.append((value & 127) | 128)
        value >>= 7
    result.append(value)
    return bytes(result)


def number(field, value):
    return varint(field << 3) + varint(value)


def message(field, value):
    return varint((field << 3) | 2) + varint(len(value)) + value


def packed(values):
    return b"".join(varint(value) for value in values)


def zigzag(value):
    if abs(value) > (1 << 31) - 1:
        raise ValueError("几何坐标差超出 MVT sint32 范围")
    return (value << 1) ^ (value >> 31)


def world(point):
    lon, lat = point[:2]
    if not math.isfinite(lon) or not math.isfinite(lat) or not -180 <= lon <= 180 or abs(lat) > 85:
        raise ValueError("几何包含 Web Mercator 范围外的坐标")
    scale = 1 << ZOOM
    return ((lon + 180) / 360 * scale,
            (1 - math.asinh(math.tan(math.radians(lat))) / math.pi) / 2 * scale)


def encode_geometry(geometry, origin, extent):
    kind = geometry["type"]
    coordinates = geometry["coordinates"]
    cursor = [0, 0]
    commands = []
    point_count = 0

    def points(source):
        nonlocal point_count
        result = []
        for point in source:
            x, y = world(point)
            position = (round((x - origin[0]) * extent), round((y - origin[1]) * extent))
            if any(abs(component) > (1 << 31) - 1 for component in position):
                raise ValueError("几何坐标超出当前读取器的 sint32 范围")
            if not result or position != result[-1]:
                result.append(position)
                point_count += 1
                if point_count > 1000000:
                    raise ValueError("单个要素超过读取器的一百万点上限")
        return result

    def command(identifier, positions):
        commands.append((len(positions) << 3) | identifier)
        for x, y in positions:
            commands.extend((zigzag(x - cursor[0]), zigzag(y - cursor[1])))
            cursor[:] = x, y

    if kind in ("Point", "MultiPoint"):
        positions = points([coordinates] if kind == "Point" else coordinates)
        if not positions:
            raise ValueError("空点几何")
        command(1, positions)
        return 1, packed(commands), point_count
    if kind in ("LineString", "MultiLineString"):
        for line in [coordinates] if kind == "LineString" else coordinates:
            positions = points(line)
            if len(positions) < 2:
                raise ValueError("线在厘米级量化后退化，未跳过该要素")
            command(1, positions[:1])
            command(2, positions[1:])
        if not commands:
            raise ValueError("空线几何")
        return 2, packed(commands), point_count
    if kind not in ("Polygon", "MultiPolygon"):
        raise ValueError(f"不支持的几何类型：{kind}")
    for polygon in [coordinates] if kind == "Polygon" else coordinates:
        if not polygon:
            raise ValueError("空多边形")
        for ring_index, ring in enumerate(polygon):
            positions = points(ring)
            if positions and positions[0] == positions[-1]:
                positions.pop()
            area = sum(a[0] * b[1] - b[0] * a[1]
                       for a, b in zip(positions, positions[1:] + positions[:1]))
            if len(set(positions)) < 3 or area == 0:
                raise ValueError("环在厘米级量化后退化，未丢弃轮廓或内洞")
            # MVT 的屏幕坐标 Y 向下：外环正面积，内洞负面积。
            if (area > 0) != (ring_index == 0):
                positions.reverse()
            command(1, positions[:1])
            command(2, positions[1:])
            commands.append(15)
    if not commands:
        raise ValueError("空面几何")
    return 3, packed(commands), point_count


def encode_value(value):
    if isinstance(value, str):
        return message(1, value.encode("utf-8"))
    if isinstance(value, bool):
        return number(7, int(value))
    if isinstance(value, int):
        if not -(1 << 63) <= value < (1 << 64):
            raise ValueError("属性整数超出 MVT 范围")
        return number(6, (value << 1) ^ (value >> 63)) if value < 0 else number(5, value)
    if isinstance(value, float) and math.isfinite(value):
        return varint((3 << 3) | 1) + struct.pack("<d", value)
    raise ValueError(f"不支持的 MVT 属性值：{value!r}")


def encode_tile(rows, extent=EXTENT):
    first = rows[0]
    x, y = world(((first[6] + first[8]) / 2, (first[7] + first[9]) / 2))
    origin = (min((1 << ZOOM) - 1, max(0, math.floor(x))),
              min((1 << ZOOM) - 1, max(0, math.floor(y))))
    keys, values, key_indices, value_indices, features = [], [], {}, {}, []
    total_points = 0
    for row in rows:
        feature = json.loads(row[10])
        tags = []
        for key, value in feature["properties"].items():
            if value is None:
                continue
            if key not in key_indices:
                key_indices[key] = len(keys)
                keys.append(key)
            encoded = encode_value(value)
            if encoded not in value_indices:
                value_indices[encoded] = len(values)
                values.append(encoded)
            tags.extend((key_indices[key], value_indices[encoded]))
        try:
            geometry_type, geometry, point_count = encode_geometry(feature["geometry"], origin, extent)
        except (KeyError, TypeError, ValueError, OverflowError) as error:
            if "量化后退化" in str(error) and extent < (1 << 24):
                # 微小轮廓和内洞使用更细网格重编码，不为压缩率静默丢弃地物。
                return encode_tile(rows, extent * 2)
            raise ValueError(f"fid={row[0]} layer={row[1]}：{error}") from error
        total_points += point_count
        if total_points > 1000000 or len(keys) > 65536 or len(values) > 65536:
            raise ValueError("MVT 块超过读取器的坐标或属性字典上限")
        features.append(number(1, row[0]) + message(2, packed(tags))
                        + number(3, geometry_type) + message(4, geometry))
    layer = (number(15, 2) + message(1, first[1].encode("utf-8"))
             + b"".join(message(2, feature) for feature in features)
             + b"".join(message(3, key.encode("utf-8")) for key in keys)
             + b"".join(message(4, value) for value in values) + number(5, extent))
    raw = message(3, layer)
    if len(raw) > MAX_RAW_BYTES:
        raise ValueError("单个 MVT 块超过 32 MiB；未发布不完整城市")
    # 标准 MVT 位于压缩封装内部；四字节长度前缀与 Qt qUncompress 兼容。
    return origin, raw, struct.pack(">I", len(raw)) + zlib.compress(raw, 6)


def migrate(source):
    directory = source.parent
    index = directory / "features.mvt.sqlite"
    pack = directory / "features.mvtpack"
    manifest = directory / "features.mvt.json"
    targets = (index, pack, manifest)
    partials = tuple(path.with_name(path.name + ".partial") for path in targets)
    stat = source.stat()
    identity = {"bytes": stat.st_size, "mtime_ns": stat.st_mtime_ns}
    if manifest.is_file() and index.is_file() and pack.is_file():
        saved = json.loads(manifest.read_text(encoding="utf-8"))
        if (saved.get("format") == FORMAT and saved.get("source") == identity
                and saved.get("index_bytes") == index.stat().st_size
                and saved.get("pack_bytes") == pack.stat().st_size):
            return {"city": directory.name, "status": "skipped", **saved}
        raise FileExistsError(f"已有不同版本 MVT，未覆盖：{directory}")
    if any(path.exists() for path in targets + partials):
        raise FileExistsError(f"发现未完成的 MVT 文件，请先检查该城市的 features.mvt*：{directory}")
    wal = source.with_name(source.name + "-wal")
    if wal.exists() and wal.stat().st_size:
        raise ValueError("源库有未合并 WAL，请先正常关闭写入程序并完成 checkpoint")
    metadata = directory / "metadata.json"
    if not metadata.is_file():
        metadata = directory / "summary.json"
    if not metadata.is_file():
        raise ValueError("缺少城市 metadata.json 或 summary.json")
    city_metadata = json.loads(metadata.read_text(encoding="utf-8-sig"))
    before = sqlite3.connect(source.resolve().as_uri() + "?mode=ro", uri=True)
    after = sqlite3.connect(partials[0])
    started = time.monotonic()
    count = 0
    digest = hashlib.sha256()
    try:
        before.execute("PRAGMA query_only=ON")
        # 按空间顺序读取会随机回查原表，缓存与只读映射减少大库重复换页。
        before.execute("PRAGMA cache_size=-65536")
        before.execute("PRAGMA mmap_size=268435456")
        before.execute("BEGIN")
        after.executescript("""
            PRAGMA journal_mode=OFF;
            PRAGMA synchronous=OFF;
            PRAGMA cache_size=-65536;
            PRAGMA foreign_keys=ON;
            CREATE TABLE mvt_info(key TEXT PRIMARY KEY,value TEXT NOT NULL);
            CREATE TABLE mvt_tiles(tile_id INTEGER PRIMARY KEY,z INTEGER NOT NULL,x INTEGER NOT NULL,y INTEGER NOT NULL,
                byte_offset INTEGER NOT NULL,byte_length INTEGER NOT NULL,raw_bytes INTEGER NOT NULL,sha256 BLOB NOT NULL);
            CREATE TABLE features(fid INTEGER PRIMARY KEY,layer TEXT NOT NULL,osm_type TEXT NOT NULL,osm_id INTEGER NOT NULL,
                min_lon REAL NOT NULL,min_lat REAL NOT NULL,max_lon REAL NOT NULL,max_lat REAL NOT NULL,
                mvt_tile INTEGER NOT NULL REFERENCES mvt_tiles(tile_id),
                search_json TEXT NOT NULL);
            CREATE VIRTUAL TABLE feature_bounds USING rtree(fid,min_lon,max_lon,min_lat,max_lat);
        """)
        after.execute("INSERT INTO mvt_info VALUES ('format',?)", (FORMAT,))
        after.execute("INSERT INTO mvt_info VALUES ('codec','qt-zlib')")
        with partials[1].open("xb") as output:
            output.write(MAGIC)
            digest.update(MAGIC)
            tile_count = 0
            last_report = 0

            def flush(rows):
                nonlocal count, tile_count, last_report
                if not rows:
                    return
                try:
                    origin, raw, encoded = encode_tile(rows)
                except ValueError:
                    if len(rows) == 1:
                        raise
                    # 大块或不同精度需求拆成更小的块，仍保留全部要素。
                    middle = len(rows) // 2
                    flush(rows[:middle])
                    flush(rows[middle:])
                    return
                tile_count += 1
                offset = output.tell()
                output.write(encoded)
                digest.update(encoded)
                after.execute("INSERT INTO mvt_tiles VALUES (?,?,?,?,?,?,?,?)",
                              (tile_count, ZOOM, *origin, offset, len(encoded), len(raw), hashlib.sha256(encoded).digest()))
                records = []
                for row in rows:
                    properties = json.loads(row[10])["properties"]
                    names = {key: properties[key] for key in NAME_FIELDS if properties.get(key)}
                    search = json.dumps({"properties": names}, ensure_ascii=False, separators=(",", ":"))
                    records.append((*row[:4], *row[6:10], tile_count, search))
                after.executemany("INSERT INTO features VALUES (?,?,?,?,?,?,?,?,?,?)", records)
                after.executemany("INSERT INTO feature_bounds VALUES (?,?,?,?,?)",
                                  ((row[0], row[6], row[8], row[7], row[9]) for row in rows))
                count += len(rows)
                if count - last_report >= 20000:
                    after.commit()
                    print(f"MVT {directory.name}: features={count} tiles={tile_count}", flush=True)
                    last_report = count

            rows, group, size = [], None, 0
            query = before.execute("SELECT fid,layer,osm_type,osm_id,tile_x,tile_y,min_lon,min_lat,max_lon,max_lat,feature_json "
                                   "FROM features ORDER BY layer,tile_x,tile_y,fid")
            for row in query:
                if row[0] <= 0:
                    raise ValueError(f"非正数 fid：{row[0]}")
                key = row[1:2] + row[4:6]
                if rows and (group != key or len(rows) >= 256 or size >= 4 * 1024 * 1024):
                    flush(rows)
                    rows, size = [], 0
                rows.append(row)
                group = key
                size += len(row[10])
            flush(rows)
            output.flush()
            os.fsync(output.fileno())
        expected = before.execute("SELECT COUNT(*) FROM features").fetchone()[0]
        after.execute("CREATE INDEX features_by_layer ON features(layer)")
        after.commit()
        if count != expected or after.execute("SELECT COUNT(*) FROM feature_bounds").fetchone()[0] != expected:
            raise ValueError("迁移前后要素或空间索引数量不一致")
        if after.execute("PRAGMA integrity_check").fetchone()[0] != "ok" or after.execute("PRAGMA foreign_key_check").fetchone():
            raise ValueError("MVT 索引完整性校验失败")
    finally:
        before.close()
        after.close()
    if identity != {"bytes": source.stat().st_size, "mtime_ns": source.stat().st_mtime_ns}:
        raise ValueError("迁移期间源库发生变化，未发布结果")
    # 仅新临时库关闭事务日志以便批量生成；完整性检查后显式落盘，再发布完成清单。
    with partials[0].open("r+b") as stream:
        os.fsync(stream.fileno())
    result = {"format": FORMAT, "source": identity, "features": count, "tiles": tile_count,
              "zoom": ZOOM, "extent": EXTENT, "adaptive_extent": True, "maximum_extent": 1 << 24,
              "codec": "qt-zlib", "geometry_policy": "whole features; no clipping",
              "city": city_metadata.get("name", directory.name), "license": city_metadata.get("license", "ODbL-1.0"),
              "index_bytes": partials[0].stat().st_size, "pack_bytes": partials[1].stat().st_size,
              "pack_sha256": digest.hexdigest(), "elapsed_seconds": round(time.monotonic() - started, 1)}
    partials[2].write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    with partials[2].open("r+b") as stream:
        os.fsync(stream.fileno())
    # 清单最后发布；应用仅在三个文件齐备时优先选取 MVT，旧库始终不被覆盖。
    partials[1].replace(pack)
    partials[0].replace(index)
    partials[2].replace(manifest)
    return {"city": directory.name, "status": "converted", **result}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", action="append", type=Path, help="包含各城市目录的根目录，可重复")
    parser.add_argument("--city", action="append", help="仅迁移指定城市目录编号，可重复")
    parser.add_argument("--workers", type=int, default=min(4, os.cpu_count() or 1), help="独立城市并行数，默认最多 4")
    args = parser.parse_args()
    roots = args.root or [PROJECT / "exports/china-city-data/databases",
                          PROJECT / "exports/geofabrik-city-data/databases", PROJECT / "exports/full-city-data"]
    sources = sorted({path.resolve() for root in roots for path in root.glob("*/features.sqlite")
                      if not args.city or path.parent.name in args.city})
    if not sources:
        parser.error("没有匹配的 features.sqlite")
    if not 1 <= args.workers <= 16:
        parser.error("--workers 必须在 1 到 16 之间")
    failures = 0
    with ProcessPoolExecutor(max_workers=min(args.workers, len(sources))) as pool:
        pending = {pool.submit(migrate, source): source for source in sources}
        for position, task in enumerate(as_completed(pending), 1):
            source = pending[task]
            print(f"[{position}/{len(sources)}] {source.parent.name}", flush=True)
            try:
                print(json.dumps(task.result(), ensure_ascii=False), flush=True)
            except Exception as error:
                failures += 1
                print(json.dumps({"city": source.parent.name, "status": "failed", "error": str(error)}, ensure_ascii=False), flush=True)
    raise SystemExit(1 if failures else 0)


if __name__ == "__main__":
    main()
