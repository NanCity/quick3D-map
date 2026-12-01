"""将 OSM PBF 转换为 quick3D-map 可查询的城市中间数据库。"""

import argparse
from collections import Counter
import csv
import json
import math
import re
from pathlib import Path
import sqlite3
import sys
import time

import osmium
from shapely import make_valid, wkb
from shapely.errors import ShapelyError
from shapely.geometry import Point, mapping, shape
from shapely.prepared import prep

from osm_features import WATER_DATA_VERSION, height_quality, layers_for


PROJECT = Path(__file__).resolve().parents[1]
ROOT = PROJECT / "exports/china-city-data"
DIRECT = (
    ("beijing", "北京市", 116.4074, 39.9042),
    ("shanghai", "上海市", 121.4737, 31.2304),
    ("tianjin", "天津市", 117.2009, 39.0842),
    ("chongqing", "重庆市", 106.5516, 29.5630),
    ("hong-kong", "香港", 114.1694, 22.3193),
    ("macau", "澳门", 113.5439, 22.1987),
)


def read_csv(path):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        return list(csv.DictReader(stream))


def jobs(root):
    result = []
    for slug, name, lon, lat in DIRECT:
        result.append({"key": "direct-" + slug, "name": name,
                       "source": root / "cities" / slug / (slug + "-261101.osm.pbf"),
                       "boundary": None, "center": [lon, lat], "id_policy": "original"})
    sources = (
        ("china-prefecture-index.csv", "prefectures", "cn-", "cn"),
        ("china-supplement-index.csv", "prefectures", "cn-", "cn"),
        ("county-city-index.csv", "county-cities", "county-", "cn"),
        ("county-city-supplement-index.csv", "county-cities", "county-", "cn"),
        ("taiwan-city-index.csv", "taiwan", "tw-", "tw"),
    )
    seen = set()
    for filename, directory, prefix, region in sources:
        for row in read_csv(root / "boundaries" / filename):
            identifier = row["osm_relation_id"]
            if not identifier.isdigit():
                raise ValueError(f"无效行政关系编号：{identifier!r}")
            key = prefix + identifier
            if key in seen:
                raise ValueError(f"重复城市目录编号：{key}")
            seen.add(key)
            boundary = row.get("boundary") or ("county-extra-" + identifier + ".osm")
            file_name = row.get("file") or (prefix + identifier + ".osm.pbf")
            # 所有路径均来自已生成索引，只允许普通文件名，避免索引意外越出数据目录。
            if Path(boundary).name != boundary or Path(file_name).name != file_name:
                raise ValueError(f"索引包含无效文件名：{key}")
            result.append({"key": key, "name": row.get("name_zh") or row["name"],
                           "source": root / "cities" / directory / file_name,
                           "boundary": root / "boundaries" / boundary,
                           "relation": int(identifier), "id_policy": region})
    return result


def boundary_geometry(job):
    path = job["boundary"]
    if path is None:
        return None, False
    if path.suffix.lower() == ".geojson":
        geometry = shape(json.loads(path.read_text(encoding="utf-8-sig"))["geometry"])
    else:
        factory = osmium.geom.WKBFactory()
        geometry = None
        for element in osmium.FileProcessor(str(path)).with_areas():
            if element.is_area() and not element.from_way() and element.orig_id() == job["relation"]:
                geometry = wkb.loads(factory.create_multipolygon(element), hex=True)
                break
        if geometry is None:
            raise ValueError(f"无法组装行政边界关系 {job['relation']}")
    repaired = not geometry.is_valid
    if repaired:
        geometry = make_valid(geometry)
    if geometry.is_empty or geometry.geom_type not in ("Polygon", "MultiPolygon"):
        raise ValueError("边界为空或修复后不是多边形，保留原数据并跳过")
    return geometry, repaired


def convert(job, root, output_root=None, terrain_mode="dem"):
    source = job["source"]
    if not source.is_file():
        raise FileNotFoundError(str(source))
    destination = (output_root if output_root is not None else root / "databases") / job["key"]
    destination.mkdir(parents=True, exist_ok=True)
    database_path = destination / "features.sqlite"
    metadata_path = destination / "metadata.json"
    temporary = destination / "features.sqlite.partial"
    meta_temporary = destination / "metadata.json.partial"
    stat = source.stat()
    if database_path.is_file() and metadata_path.is_file():
        metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
        if (metadata.get("key") == job["key"] and metadata.get("source_bytes") == stat.st_size
                and metadata.get("source_mtime_ns") == stat.st_mtime_ns):
            if metadata.get("terrain_mode", "dem") != terrain_mode:
                raise ValueError("目标库的高程模式不同，请使用独立输出目录")
            if metadata.get("water_data_version", 0) < WATER_DATA_VERSION:
                raise ValueError("现有城市库未包含新版水域与河流线提取；可用 update_city_water_data.py 补充原库，或用 --output-root 指定新目录生成")
            return "skipped"
        raise FileExistsError(f"已存在不同来源的数据库，未覆盖：{destination}")
    if any(path.exists() for path in (database_path, metadata_path, temporary, meta_temporary)):
        raise FileExistsError(f"发现未完成或不完整的旧结果，未覆盖：{destination}")
    boundary, repaired = boundary_geometry(job)
    prepared = prep(boundary) if boundary is not None else None
    center = job.get("center")
    if center is None:
        point = boundary.representative_point()
        center = [point.x, point.y]
    center_source = "preset" if job.get("center") else "boundary_representative_point"
    database = sqlite3.connect(temporary)
    counts, heights, errors = Counter(), Counter(), Counter()
    examples, rows, bounds = [], [], []
    fid = 0
    next_report = 20000
    started = time.monotonic()
    try:
        database.execute("CREATE TABLE features (fid INTEGER PRIMARY KEY, layer TEXT NOT NULL, osm_type TEXT NOT NULL, "
                         "osm_id INTEGER NOT NULL, tile_x INTEGER NOT NULL, tile_y INTEGER NOT NULL, "
                         "min_lon REAL NOT NULL, min_lat REAL NOT NULL, max_lon REAL NOT NULL, max_lat REAL NOT NULL, feature_json TEXT NOT NULL)")
        database.execute("CREATE VIRTUAL TABLE feature_bounds USING rtree(fid, min_lon, max_lon, min_lat, max_lat)")
        factory = osmium.geom.WKBFactory()

        def flush():
            if rows:
                database.executemany("INSERT INTO features VALUES (?,?,?,?,?,?,?,?,?,?,?)", rows)
                database.executemany("INSERT INTO feature_bounds VALUES (?,?,?,?,?)", bounds)
                database.commit()
                rows.clear()
                bounds.clear()

        processor = osmium.FileProcessor(str(source)).with_areas()
        timestamp = processor.header.get("osmosis_replication_timestamp")
        for element in processor:
            # 有同名城市节点时优先定位到居民点，而非可能偏远的行政区几何中心。
            if element.is_node() and element.tags.get("place") in ("city", "town") and center_source != "place_node":
                names = (element.tags.get("name"), element.tags.get("name:zh"), element.tags.get("name:zh-Hans"))
                if job["name"] in names:
                    try:
                        position = Point(element.location.lon, element.location.lat)
                        if prepared is None or prepared.intersects(position):
                            center = [position.x, position.y]
                            center_source = "place_node"
                    except (RuntimeError, ValueError):
                        pass
            layers = layers_for(element)
            if not layers:
                continue
            try:
                if element.is_node():
                    geometry = Point(element.location.lon, element.location.lat)
                    kind, identifier = "node", element.id
                elif element.is_way():
                    geometry = wkb.loads(factory.create_linestring(element), hex=True)
                    kind, identifier = "way", element.id
                else:
                    geometry = wkb.loads(factory.create_multipolygon(element), hex=True)
                    kind, identifier = ("way" if element.from_way() else "relation"), element.orig_id()
                if geometry.is_empty or (prepared is not None and not prepared.intersects(geometry)):
                    continue
                left, bottom, right, top = geometry.bounds
                tags = {tag.k: tag.v for tag in element.tags}
                properties = dict(tags)
                properties.update({"mapviewer:osm_type": kind, "mapviewer:osm_id": identifier,
                                   "mapviewer:source": "OpenStreetMap contributors"})
                feature = {"type": "Feature", "id": f"{kind}/{identifier}", "properties": properties, "geometry": mapping(geometry)}
                encoded = json.dumps(feature, ensure_ascii=False, separators=(",", ":"), allow_nan=False)
                tile_x = math.floor(((left + right) / 2 + 180) / .02)
                tile_y = math.floor(((bottom + top) / 2 + 90) / .02)
                for layer in layers:
                    fid += 1
                    rows.append((fid, layer, kind, identifier, tile_x, tile_y, left, bottom, right, top, encoded))
                    bounds.append((fid, left, right, bottom, top))
                    counts[layer] += 1
                    if layer in ("buildings", "building_parts"):
                        heights[layer + ":" + height_quality(tags)] += 1
                if len(rows) >= 2000:
                    flush()
                if fid >= next_report:
                    print("PROGRESS", job["key"], job["name"], "features", fid, flush=True)
                    next_report += 20000
            except (RuntimeError, ValueError, KeyError, OverflowError, ShapelyError) as error:
                errors[type(error).__name__] += 1
                if len(examples) < 20:
                    examples.append({"type": element.type_str(), "id": element.id, "error": str(error)})
        flush()
        if fid == 0:
            raise ValueError("区域没有可用的建筑、道路、水域或植被要素，未发布空数据库")
        database.execute("CREATE INDEX features_by_tile ON features(layer, tile_x, tile_y)")
        database.commit()
        if database.execute("PRAGMA quick_check").fetchone()[0] != "ok":
            raise ValueError("SQLite 完整性检查失败")
        if database.execute("SELECT count(*) FROM features").fetchone()[0] != fid:
            raise ValueError("SQLite 要素数量检查失败")
        if database.execute("SELECT count(*) FROM feature_bounds").fetchone()[0] != fid:
            raise ValueError("SQLite 空间索引数量检查失败")
    finally:
        database.close()
    metadata = {"key": job["key"], "name": job["name"], "center": center, "center_source": center_source,
                "source": str(source.resolve()), "source_bytes": stat.st_size, "source_mtime_ns": stat.st_mtime_ns,
                "source_timestamp_utc": timestamp, "license": "ODbL-1.0",
                "boundary": str(job["boundary"].resolve()) if job["boundary"] else None,
                "boundary_policy": "intersects; preserve complete geometry" if prepared else "provider extract extent",
                "boundary_repaired": repaired, "id_policy": job["id_policy"], "counts": dict(counts),
                "water_data_version": WATER_DATA_VERSION,
                "building_height_quality": dict(heights), "geometry_errors": dict(errors),
                "geometry_error_examples": examples, "database_features": fid,
                "elapsed_seconds": round(time.monotonic() - started, 1)}
    # 仅记录导入时的地面模式；当前查看器统一使用零高程，PBF 不提供地面 DEM。
    metadata["terrain_mode"] = terrain_mode
    if terrain_mode == "flat":
        metadata["terrain_reference"] = "synthetic zero plane; no DEM or HGT"
    meta_temporary.write_text(json.dumps(metadata, ensure_ascii=False, indent=2), encoding="utf-8")
    temporary.replace(database_path)
    meta_temporary.replace(metadata_path)
    return "converted"


def main():
    parser = argparse.ArgumentParser(description="将 OSM PBF 提取为城市中间 SQLite，供后续 MVT 转换。")
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--output-root", type=Path, help="将新版城市库生成到独立目录，保留现有数据库")
    parser.add_argument("--source-pbf", type=Path, help="使用独立 PBF；需明确指定一个城市及独立输出目录")
    parser.add_argument("--terrain-mode", choices=("dem", "flat"), default="flat", help="flat 为不读取高程的平面预览")
    parser.add_argument("--city", action="append", help="仅转换指定目录编号；可重复指定")
    parser.add_argument("--name", help="独立 PBF 的显示名称；不依赖历史城市清单")
    parser.add_argument("--center", type=float, nargs=2, metavar=("LON", "LAT"), help="独立 PBF 的初始中心，经度在前")
    parser.add_argument("--boundary", type=Path, help="可选 GeoJSON Feature 或 OSM 行政边界；未指定时读取整份 PBF")
    parser.add_argument("--relation", type=int, help="OSM 边界文件中的行政关系编号；GeoJSON 不需要")
    parser.add_argument("--offset", type=int, default=0, help="跳过清单中的前 N 个城市")
    parser.add_argument("--limit", type=int, default=None, help="最多处理指定数量的城市")
    args = parser.parse_args()
    root = args.root.resolve()
    selected = set(args.city or ())
    if (args.source_pbf or args.terrain_mode == "flat") and (len(selected) != 1 or not args.output_root):
        parser.error("独立 PBF 或无高程预览需要指定一个 --city 和 --output-root")
    if args.name is not None:
        if not args.source_pbf or len(selected) != 1 or not args.center or not args.output_root:
            parser.error("独立导入需要 --source-pbf、一个 --city、--name、--center 和 --output-root")
        key = next(iter(selected))
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{0,99}", key) or not args.name.strip():
            parser.error("城市编号只能包含字母、数字、下划线和连字符；名称不能为空")
        lon, lat = args.center
        if not all(math.isfinite(value) for value in args.center) or not -180 <= lon <= 180 or not -80 <= lat <= 80:
            parser.error("中心需为有效经纬度：经度 ±180，纬度 ±80")
        if not args.source_pbf.is_file() or (args.boundary and not args.boundary.is_file()):
            parser.error("PBF 或边界文件不存在")
        if args.boundary and args.boundary.suffix.lower() != ".geojson" and not args.relation:
            parser.error("OSM 边界需要 --relation 指定行政关系编号")
        # 独立入口直接构造任务，不再读取已清理的城市索引和行政区清单。
        entries = [{"key": key, "name": args.name.strip(), "source": args.source_pbf.resolve(),
                    "center": list(args.center), "boundary": args.boundary.resolve() if args.boundary else None,
                    "relation": args.relation, "id_policy": "original"}]
    else:
        if args.center or args.boundary or args.relation:
            parser.error("独立导入参数需要同时指定 --name")
        if not (root / "boundaries/china-prefecture-index.csv").is_file():
            parser.error("历史城市清单缺失；请使用 --name 和 --center 从独立 PBF 导入")
        entries = jobs(root)
    if args.offset < 0 or (args.limit is not None and args.limit < 1):
        parser.error("offset 不能为负数，limit 必须为正数")
    unknown = selected - {entry["key"] for entry in entries}
    if unknown:
        parser.error("未知城市编号：" + ", ".join(sorted(unknown)))
    total = Counter()
    stop = None if args.limit is None else args.offset + args.limit
    for job in entries[args.offset:stop]:
        if selected and job["key"] not in selected:
            continue
        if args.source_pbf:
            job = {**job, "source": args.source_pbf.resolve(), "id_policy": "original"}
        try:
            status = convert(job, root, args.output_root.resolve() if args.output_root else None, args.terrain_mode)
            total[status] += 1
            print(status, job["key"], job["name"], flush=True)
        except Exception as error:
            total["failed"] += 1
            failure_root = root / "conversion-failures"
            failure_root.mkdir(parents=True, exist_ok=True)
            failure_path = failure_root / (job["key"] + ".json")
            if not failure_path.exists():
                failure_path.write_text(json.dumps({"key": job["key"], "name": job["name"],
                                                    "error": repr(error)}, ensure_ascii=False, indent=2), encoding="utf-8")
            print("FAILED", job["key"], job["name"], repr(error), file=sys.stderr, flush=True)
    print("RESULT", json.dumps(dict(total), ensure_ascii=False), flush=True)
    return 1 if total["failed"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
