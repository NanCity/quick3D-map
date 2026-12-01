"""按经纬度范围下载 Mapzen Skadi HGT；可中断后重新执行。"""

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor, as_completed
from datetime import datetime, timezone
import gzip
import hashlib
import io
import json
import math
from pathlib import Path
import shutil
import time
import urllib.error
import urllib.request
import uuid

import numpy as np



PROJECT = Path(__file__).resolve().parents[1]
CACHE = PROJECT / "exports/terrain-cache"
STATE = PROJECT / "exports/terrain"
HGT_SIZE = 3601 * 3601 * 2
VALID_SIZES = {1201 * 1201 * 2, HGT_SIZE}
SOURCES = (
    "https://elevation-tiles-prod.s3.us-east-1.amazonaws.com/skadi",
    "https://elevation-tiles-prod.s3.amazonaws.com/skadi",
)
ATTRIBUTION = "https://github.com/tilezen/joerd/blob/master/docs/attribution.md"


def utc_now():
    return datetime.now(timezone.utc).isoformat()


def atomic_json(path, value):
    temporary = path.with_name(path.name + "." + uuid.uuid4().hex + ".partial")
    temporary.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")
    temporary.replace(path)


def tile_name(latitude, longitude):
    return f"{'N' if latitude >= 0 else 'S'}{abs(latitude):02d}{'E' if longitude >= 0 else 'W'}{abs(longitude):03d}"


def make_plan(bounds, margin_meters):
    west, south, east, north = bounds
    latitude_margin = margin_meters / 111319.490793
    longitude_margin = latitude_margin / math.cos(math.radians(max(abs(south), abs(north))))
    # 范围按西、南、东、北给出；跨日期变更线需拆成两个范围。
    west, east = max(-180, west - longitude_margin), min(180, east + longitude_margin)
    south, north = max(-80, south - latitude_margin), min(80, north + latitude_margin)
    tiles = []
    for latitude in range(math.floor(south), math.ceil(north)):
        for longitude in range(math.floor(west), math.ceil(east)):
            tiles.append({"name": tile_name(latitude, longitude), "latitude": latitude,
                          "longitude": longitude, "cities": ["bbox"], "priority": False})
    return {"version": 1, "created_utc": utc_now(), "source": "Mapzen Terrain Tiles / Skadi",
            "source_registry": "https://registry.opendata.aws/terrain-tiles/", "attribution": ATTRIBUTION,
            "bounds": list(bounds), "margin_meters": margin_meters, "cache_directory": str(CACHE),
            "raw_bytes_upper_estimate": len(tiles) * HGT_SIZE,
            "cities": [{"key": "bbox", "name": "自定义范围", "center": [(west + east) / 2, (south + north) / 2],
                        "coverage_policy": "bounding_box", "converted_database": False, "tiles": [tile["name"] for tile in tiles]}],
            "tiles": tiles, "planning_errors": []}


def inspect_hgt(path):
    data = path.read_bytes()
    if len(data) not in VALID_SIZES:
        raise ValueError(f"HGT 文件大小无效：{len(data)}")
    values = np.frombuffer(data, dtype=">i2")
    valid = values != -32768
    valid_count = int(np.count_nonzero(valid))
    if not valid_count:
        raise ValueError("高程文件全部为缺测值")
    heights = values[valid]
    minimum, maximum = int(heights.min()), int(heights.max())
    if minimum <= -12000 or maximum >= 10000:
        raise ValueError(f"高程超出程序支持范围：{minimum} .. {maximum}")
    return {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(),
            "grid_size": math.isqrt(len(data) // 2), "void_samples": len(values) - valid_count,
            "minimum_meters": minimum, "maximum_meters": maximum}


def fetch_tile(tile, attempts):
    name = tile["name"]
    target = CACHE / (name + ".hgt")
    record_path = STATE / "tiles" / (name + ".json")
    if target.exists():
        # 不覆盖已有高程；无来源记录的旧文件也校验，但不冒称为本次下载。
        try:
            previous = json.loads(record_path.read_text(encoding="utf-8")) if record_path.is_file() else {}
            stat = target.stat()
            if (previous.get("sha256") and previous.get("bytes") == stat.st_size
                    and previous.get("mtime_ns") == stat.st_mtime_ns and stat.st_size in VALID_SIZES):
                return {**previous, "status": "existing", "name": name}
            details = inspect_hgt(target)
            record = {"name": name, "status": "existing", "origin": "preexisting_file",
                      "validated_utc": utc_now(), "mtime_ns": stat.st_mtime_ns, **details}
            atomic_json(record_path, record)
            return record
        except Exception as error:
            return {"name": name, "status": "invalid_existing", "error": repr(error)}
    errors = []
    for attempt in range(attempts):
        base = SOURCES[attempt % len(SOURCES)]
        url = f"{base}/{name[:3]}/{name}.hgt.gz"
        temporary = target.with_name(target.name + "." + uuid.uuid4().hex + ".partial")
        try:
            request = urllib.request.Request(url, headers={"User-Agent": "quick3D-map-TerrainDownloader/1.0"})
            with urllib.request.urlopen(request, timeout=45) as response:
                packed = response.read(32 * 1024 * 1024 + 1)
                etag = response.headers.get("ETag", "")
                expected = response.headers.get("Content-Length")
            if len(packed) > 32 * 1024 * 1024 or (expected and len(packed) != int(expected)):
                raise ValueError("压缩高程响应不完整或超过大小限制")
            # 解压限制输出大小，并读到结尾验证 gzip CRC，避免发布半张高程。
            with gzip.GzipFile(fileobj=io.BytesIO(packed)) as compressed:
                data = compressed.read(HGT_SIZE + 1)
            if len(data) != HGT_SIZE:
                raise ValueError(f"下载高程不是 3601×3601 HGT：{len(data)}")
            temporary.write_bytes(data)
            details = inspect_hgt(temporary)
            if target.exists():
                raise FileExistsError(f"下载时出现同名高程，未覆盖：{target}")
            temporary.replace(target)
            record = {"name": name, "status": "downloaded", "url": url, "etag": etag,
                      "compressed_bytes": len(packed), "downloaded_utc": utc_now(),
                      "mtime_ns": target.stat().st_mtime_ns, "attribution": ATTRIBUTION, **details}
            atomic_json(record_path, record)
            return record
        except Exception as error:
            errors.append({"url": url, "error": repr(error)})
            if temporary.exists():
                temporary.unlink()
            if target.exists():
                # 文件已发布但旁车记录写入失败时，保留高程供下次重新校验。
                break
            if isinstance(error, urllib.error.HTTPError) and error.code == 404 and attempt >= 1:
                break
            if attempt + 1 < attempts:
                time.sleep(min(2 ** attempt, 8))
    return {"name": name, "status": "failed", "errors": errors}


def write_progress(plan, results, running):
    counts = Counter(result["status"] for result in results.values())
    available = {name for name, result in results.items() if result["status"] in ("downloaded", "existing")}
    coverage = []
    for city in plan["cities"]:
        missing = [name for name in city["tiles"] if name not in available]
        voids = [name for name in city["tiles"] if name in available and results[name].get("void_samples", 0)]
        coverage.append({"key": city["key"], "name": city["name"], "required_tiles": len(city["tiles"]),
                         "missing_tiles": missing, "tiles_with_void_samples": voids,
                         "tile_files_complete": not missing, "converted_database": city["converted_database"]})
    progress = {"updated_utc": utc_now(), "running": running, "total_tiles": len(plan["tiles"]),
                "total_cities": len(plan["cities"]), "finished_tiles": len(results),
                "available_tiles": len(available), "pending_tiles": len(plan["tiles"]) - len(results),
                "counts": dict(counts), "cities_with_all_tile_files": sum(item["tile_files_complete"] for item in coverage),
                "raw_available_bytes": sum(result.get("bytes", 0) for result in results.values()
                                           if result["status"] in ("downloaded", "existing")),
                "planning_errors": plan["planning_errors"]}
    atomic_json(STATE / "progress.json", progress)
    atomic_json(STATE / "city-coverage.json", coverage)
    atomic_json(STATE / "failures.json", [result for result in results.values()
                                         if result["status"] not in ("downloaded", "existing")])
    return progress


def main():
    global CACHE, STATE
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--plan-only", action="store_true")
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--attempts", type=int, default=4)
    parser.add_argument("--margin-meters", type=float, default=10000)
    parser.add_argument("--reuse-plan", action="store_true")
    parser.add_argument("--bbox", nargs=4, type=float, metavar=("WEST", "SOUTH", "EAST", "NORTH"),
                        help="下载范围，顺序为西经度、南纬度、东经度、北纬度")
    parser.add_argument("--cache-dir", type=Path, default=CACHE)
    parser.add_argument("--state-dir", type=Path, default=STATE)
    args = parser.parse_args()
    if bool(args.bbox) == args.reuse_plan:
        parser.error("需要且只能指定 --bbox 或 --reuse-plan")
    if args.bbox:
        west, south, east, north = args.bbox
        if not all(math.isfinite(value) for value in args.bbox) or not (-180 <= west < east <= 180 and -80 <= south < north <= 80):
            parser.error("范围须满足 -180 ≤ 西 < 东 ≤ 180，-80 ≤ 南 < 北 ≤ 80")
    CACHE = args.cache_dir.resolve()
    STATE = args.state_dir.resolve()
    if not 1 <= args.workers <= 8 or not 1 <= args.attempts <= 8 or not 0 <= args.margin_meters <= 20000:
        parser.error("workers/attempts 须为 1..8，margin-meters 须为 0..20000")
    STATE.mkdir(parents=True, exist_ok=True)
    (STATE / "tiles").mkdir(exist_ok=True)
    CACHE.mkdir(parents=True, exist_ok=True)
    # Windows 的字节锁随进程退出自动释放，避免重复后台任务争写同一瓦片。
    import msvcrt
    with (STATE / "download.lock").open("a+b") as lock:
        if lock.seek(0, 2) == 0:
            lock.write(b"0")
            lock.flush()
        lock.seek(0)
        msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        plan_path = STATE / "plan.json"
        plan = json.loads(plan_path.read_text(encoding="utf-8")) if args.reuse_plan else make_plan(args.bbox, args.margin_meters)
        if Path(plan["cache_directory"]).resolve() != CACHE:
            parser.error("续传计划的缓存目录与 --cache-dir 不一致")
        atomic_json(plan_path, plan)
        estimated = plan["raw_bytes_upper_estimate"]
        print("PLAN", json.dumps({"cities": len(plan["cities"]), "tiles": len(plan["tiles"]),
                                  "raw_gib": round(estimated / 1024 ** 3, 2),
                                  "planning_errors": plan["planning_errors"]}, ensure_ascii=False), flush=True)
        if args.plan_only:
            return 1 if plan["planning_errors"] else 0
        existing_bytes = sum(path.stat().st_size for path in CACHE.glob("*.hgt"))
        if shutil.disk_usage(CACHE).free < max(0, estimated - existing_bytes) + 2 * 1024 ** 3:
            raise OSError("磁盘可用空间不足以容纳规划高程及 2 GiB 余量")
        results = {}
        write_progress(plan, results, True)
        with (STATE / "download-events.jsonl").open("a", encoding="utf-8") as events:
            with ThreadPoolExecutor(max_workers=args.workers) as pool:
                futures = {pool.submit(fetch_tile, tile, args.attempts): tile for tile in plan["tiles"]}
                for future in as_completed(futures):
                    tile = futures[future]
                    try:
                        record = future.result()
                    except Exception as error:
                        record = {"name": tile["name"], "status": "failed", "error": repr(error)}
                    results[record["name"]] = record
                    events.write(json.dumps({"utc": utc_now(), **record}, ensure_ascii=False) + "\n")
                    events.flush()
                    progress = write_progress(plan, results, True)
                    print("TILE", len(results), "/", len(plan["tiles"]), record["name"], record["status"],
                          "available", progress["available_tiles"], "complete cities",
                          progress["cities_with_all_tile_files"], flush=True)
        progress = write_progress(plan, results, False)
        print("RESULT", json.dumps(progress, ensure_ascii=False), flush=True)
        return 1 if progress["counts"].get("failed", 0) or progress["counts"].get("invalid_existing", 0) or plan["planning_errors"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
