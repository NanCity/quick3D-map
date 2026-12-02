"""下载省级 OSM 原始数据，分别生成南京或阿克苏及周边的 Valhalla 离线路网。"""

import argparse
import gc
import hashlib
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import urllib.request
import urllib.error
import uuid


ROOT = Path(__file__).resolve().parents[1]
TOOLKIT = ROOT / "build-tools" / "navigation"
DATA_ROOT = ROOT / "exports" / "navigation"
CITY_PROFILES = {
    "nanjing": {
        "name": "南京市", "region": "jiangsu",
        "locations": [{"lat": 32.0417, "lon": 118.7841}, {"lat": 32.0603, "lon": 118.7969}],
        "limitations": ["仅使用江苏源数据，安徽一侧道路可能缺失"],
    },
    "aksu": {
        "name": "阿克苏市", "region": "xinjiang", "boundary_relation": 2748928,
        "locations": [{"lat": 41.1686701, "lon": 80.2581875}, {"lat": 41.174, "lon": 80.272}],
        "limitations": ["仅包含阿克苏及周边新疆道路，不包含南京至阿克苏的沿途路网"],
    },
    "nanjing-aksu": {
        "name": "南京—阿克苏连续路网", "region": None,
        "locations": [{"lat": 32.0417, "lon": 118.7841}, {"lat": 41.1686701, "lon": 80.2581875}],
        "examples": [
            ("auto", [{"lat": 32.0417, "lon": 118.7841}, {"lat": 41.1686701, "lon": 80.2581875}]),
            ("auto", [{"lat": 41.1686701, "lon": 80.2581875}, {"lat": 32.0417, "lon": 118.7841}]),
            ("pedestrian", [{"lat": 32.0417, "lon": 118.7841}, {"lat": 32.0603, "lon": 118.7969}]),
            ("pedestrian", [{"lat": 41.1686701, "lon": 80.2581875}, {"lat": 41.174, "lon": 80.272}]),
        ],
        "limitations": ["仅含江苏、山东、河南、陕西、宁夏、甘肃、新疆的道路，可能需要绕行", "未下载安徽", "长距离跨城示例为驾车，步行保留引擎的距离限制"],
    },
}
if TOOLKIT.is_dir():
    sys.path.insert(0, str(TOOLKIT))


def file_digest(path, algorithm="sha256"):
    digest = hashlib.new(algorithm)
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def save_json(path, data):
    temporary = path.with_name(path.name + ".part")
    temporary.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    temporary.replace(path)


def download_source(region, snapshot, source_dir):
    name = f"{region}-{snapshot}.osm.pbf"
    url = "https://download.geofabrik.de/asia/china/" + name
    with urllib.request.urlopen(url + ".md5", timeout=60) as response:
        checksum_text = response.read(4096).decode("ascii").strip()
    expected = checksum_text.split()[0].lower()
    if not re.fullmatch(r"[0-9a-f]{32}", expected):
        raise ValueError("来源校验清单格式无效：" + url)
    target = source_dir / name
    if target.exists():
        if file_digest(target, "md5") != expected:
            raise ValueError("已有来源文件校验不符，拒绝覆盖：" + str(target))
        print("已复用来源", target.name, flush=True)
    else:
        partial = target.with_name(target.name + ".part")
        # 中断下载可以续传；服务器未接受 Range 时仅重新写本工具自己的临时文件。
        for attempt in range(3):
            try:
                offset = partial.stat().st_size if partial.exists() else 0
                headers = {"Range": f"bytes={offset}-"} if offset else {}
                request = urllib.request.Request(url, headers=headers)
                with urllib.request.urlopen(request, timeout=60) as response:
                    resumed = offset and response.status == 206
                    if resumed and not response.headers.get("Content-Range", "").startswith(f"bytes {offset}-"):
                        raise ValueError("服务器返回了不匹配的续传范围")
                    completed = offset if resumed else 0
                    reported = completed
                    print("下载", name, "续传字节", completed, flush=True)
                    with partial.open("ab" if resumed else "wb") as output:
                        while block := response.read(1024 * 1024):
                            output.write(block)
                            completed += len(block)
                            if completed - reported >= 16 * 1024 * 1024:
                                print(name, completed // (1024 * 1024), "MiB", flush=True)
                                reported = completed
                        output.flush()
                        os.fsync(output.fileno())
                if file_digest(partial, "md5") != expected:
                    raise ValueError("来源下载校验不符：" + name)
                partial.replace(target)
                break
            except (OSError, urllib.error.URLError):
                if attempt == 2:
                    raise
                time.sleep(attempt + 1)
    return {
        "region": region, "file": target.name, "url": url,
        "md5": expected, "sha256": file_digest(target), "bytes": target.stat().st_size,
    }


def relation_bounds(source_path, relation_id, expected_name):
    import osmium

    ways = set()
    found_name = ""
    for relation in osmium.FileProcessor(str(source_path), osmium.osm.RELATION):
        if relation.id == relation_id:
            found_name = relation.tags.get("name:zh", relation.tags.get("name", ""))
            ways = {member.ref for member in relation.members if member.type == "w" and member.role in ("outer", "inner", "")}
            break
    if not ways or expected_name not in found_name:
        raise ValueError(f"未找到 {expected_name} 的完整行政边界关系 {relation_id}，实际名称：{found_name}")
    # 只收集行政边界的成员节点，不能用完整河流、长途公路的外包框代表城市范围。
    nodes = set()
    found_ways = set()
    for way in osmium.FileProcessor(str(source_path), osmium.osm.WAY):
        if way.id in ways:
            found_ways.add(way.id)
            nodes.update(node.ref for node in way.nodes)
    if found_ways != ways:
        raise ValueError("省级源数据未收齐城市边界成员道路")
    west, south, east, north = 180.0, 90.0, -180.0, -90.0
    remaining = set(nodes)
    for node in osmium.FileProcessor(str(source_path), osmium.osm.NODE):
        if node.id in remaining and node.location.valid():
            west, east = min(west, node.location.lon), max(east, node.location.lon)
            south, north = min(south, node.location.lat), max(north, node.location.lat)
            remaining.remove(node.id)
    if remaining or not nodes:
        raise ValueError("省级源数据未收齐城市边界节点")
    print("行政边界", expected_name, relation_id, [west, south, east, north], flush=True)
    return [west, south, east, north]


def navigation_bounds(margin_km, city="nanjing", source_path=None):
    if city == "aksu":
        profile = CITY_PROFILES[city]
        west, south, east, north = relation_bounds(source_path, profile["boundary_relation"], profile["name"])
        latitude_margin = margin_km * 1000 / 111319.490793
        longitude_margin = latitude_margin / math.cos(math.radians((south + north) * 0.5))
        return [west - longitude_margin, south - latitude_margin, east + longitude_margin, north + latitude_margin]
    boundary = json.loads((ROOT / "exports/full-city-data/nanjing/boundary.geojson").read_text(encoding="utf-8"))

    def coordinates(value):
        if isinstance(value, dict):
            if "coordinates" in value:
                yield from coordinates(value["coordinates"])
            elif "geometry" in value:
                yield from coordinates(value["geometry"])
            elif "features" in value:
                yield from coordinates(value["features"])
        elif isinstance(value, list):
            if len(value) >= 2 and isinstance(value[0], (int, float)):
                yield value[:2]
            else:
                for child in value:
                    yield from coordinates(child)

    points = list(coordinates(boundary))
    if not points:
        raise ValueError("南京边界缺少坐标")
    west, south = min(p[0] for p in points), min(p[1] for p in points)
    east, north = max(p[0] for p in points), max(p[1] for p in points)
    latitude_margin = margin_km * 1000 / 111319.490793
    longitude_margin = latitude_margin / math.cos(math.radians((south + north) * 0.5))
    return [west - longitude_margin, south - latitude_margin, east + longitude_margin, north + latitude_margin]


def extract_source(source, source_dir, bounds, region_dir, city="nanjing"):
    import osmium

    input_path = source_dir / source["file"]
    output_path = region_dir / (source["region"] + "-" + city + ".osm.pbf")
    metadata_path = output_path.with_suffix(output_path.suffix + ".json")
    identity = {"source_sha256": source["sha256"], "bounds": bounds}
    if output_path.exists():
        if metadata_path.is_file() and json.loads(metadata_path.read_text(encoding="utf-8")) == identity:
            print("已复用区域提取", output_path.name, flush=True)
            return output_path
        raise ValueError("已有区域提取来源不匹配，拒绝覆盖：" + str(output_path))
    temporary = output_path.with_name(output_path.stem + ".part.osm.pbf")
    west, south, east, north = bounds
    selected = 0
    print("提取区域", input_path.name, bounds, flush=True)
    # 前向引用收齐道路与限制关系，反向引用补齐完整节点；保留引用对象的通行标签。
    with osmium.ForwardReferenceWriter(str(temporary), str(input_path), overwrite=True,
                                       back_references=True, remove_tags=False,
                                       forward_relation_depth=0, backward_relation_depth=1) as writer:
        for node in osmium.FileProcessor(str(input_path), osmium.osm.NODE):
            if node.location.valid() and west <= node.location.lon <= east and south <= node.location.lat <= north:
                writer.add_node(node)
                selected += 1
    temporary.replace(output_path)
    save_json(metadata_path, identity)
    print("提取完成", output_path.name, "区域内节点", selected, "字节", output_path.stat().st_size, flush=True)
    return output_path


def merge_extracts(paths, output, identity):
    import osmium

    identity_path = output.with_suffix(output.suffix + ".json")
    if output.exists():
        if identity_path.is_file() and json.loads(identity_path.read_text(encoding="utf-8"))["identity"] == identity:
            print("已复用区域原始路网", flush=True)
            return
        raise ValueError("已有区域路网来源不匹配，拒绝覆盖：" + str(output))
    temporary = output.with_name(output.stem + ".part.osm.pbf")
    processors = [osmium.FileProcessor(str(path)) for path in paths]
    counts = {"nodes": 0, "ways": 0, "relations": 0, "restriction_relations": 0}
    print("合并区域数据并按 OSM 编号去重", flush=True)
    with osmium.SimpleWriter(str(temporary), overwrite=True) as writer:
        for group in osmium.zip_processors(*processors):
            objects = [item for item in group if item is not None]
            item = max(objects, key=lambda value: value.version)
            writer.add(item)
            kind = "nodes" if item.is_node() else "ways" if item.is_way() else "relations"
            counts[kind] += 1
            if item.is_relation() and item.tags.get("type", "").startswith("restriction"):
                counts["restriction_relations"] += 1
    temporary.replace(output)
    save_json(identity_path, {"identity": identity, "counts": counts, "sha256": file_digest(output)})
    print("区域原始路网完成", counts, flush=True)


def build_graph(region_dir, pbf, workers, city="nanjing"):
    from valhalla import Actor, get_config

    profile = CITY_PROFILES[city]
    manifest_path = region_dir / "manifest.json"
    if manifest_path.exists():
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        if (manifest.get("ready") and manifest.get("pbf_sha256") == file_digest(pbf)
                and (region_dir / "valhalla.json").is_file()
                and len(list((region_dir / "tiles").rglob("*.gph"))) == manifest.get("tile_count", -1)):
            print(profile["name"], "离线路网已生成", manifest_path, flush=True)
            return
        raise ValueError("已有路网清单不匹配，拒绝覆盖：" + str(manifest_path))
    # 独立构建目录保留中断现场，避免失败时破坏已有路网。
    build_dir = region_dir / (".build-" + uuid.uuid4().hex[:12])
    tiles = build_dir / "tiles"
    tiles.mkdir(parents=True)
    final_tiles = region_dir / "tiles"
    if final_tiles.exists():
        raise ValueError("已有正式路网目录，拒绝覆盖：" + str(final_tiles))
    config = get_config(tile_extract="", tile_dir=str(tiles), verbose=True)
    config["mjolnir"]["concurrency"] = workers
    if city == "nanjing-aksu":
        config["service_limits"]["auto"]["max_distance"] = 8000000.0
        # 只按需缓存瓦片，避免长途查询把全部图同时留在内存中。
        config["mjolnir"]["max_cache_size"] = 268435456
        config["mjolnir"]["use_lru_mem_cache"] = True
    config["mjolnir"]["admin"] = str(build_dir / "admin.sqlite")
    # 清空发行包的 Linux 默认路径；本次只准备不带出发时间的驾车、步行路网。
    for key in ("traffic_extract", "landmarks", "timezone", "transit_dir", "transit_feeds_dir"):
        config["mjolnir"][key] = ""
    config["httpd"]["service"]["listen"] = "tcp://127.0.0.1:8002"
    config_path = build_dir / "valhalla.json"
    save_json(config_path, config)
    environment = os.environ.copy()
    environment["PYTHONPATH"] = str(TOOLKIT)
    binary_dir = TOOLKIT / "valhalla" / "bin"
    environment["PATH"] = os.pathsep.join((str(TOOLKIT / "pyvalhalla.libs"), str(binary_dir), environment.get("PATH", "")))
    log_path = build_dir / "build.log"
    print("生成 Valhalla 路网，工作线程", workers, "日志", log_path, flush=True)
    with log_path.open("w", encoding="utf-8") as log:
        subprocess.run([str(binary_dir / "valhalla_build_admins.exe"), "-c", str(config_path), str(pbf)],
                       env=environment, cwd=build_dir, stdout=log, stderr=subprocess.STDOUT, check=True)
        subprocess.run([str(binary_dir / "valhalla_build_tiles.exe"), "-c", str(config_path), "-j", str(workers), str(pbf)],
                       env=environment, cwd=build_dir, stdout=log, stderr=subprocess.STDOUT, check=True)
    graph_files = list(tiles.rglob("*.gph"))
    if not graph_files:
        raise ValueError("生成器没有输出路网瓦片，请检查 " + str(log_path))
    actor = Actor(config)
    examples = []
    requests = profile.get("examples", [(mode, profile["locations"]) for mode in ("auto", "pedestrian")])
    for mode, locations in requests:
        result = actor.route({
            "locations": locations,
            "costing": mode, "format": "osrm", "shape_format": "geojson", "language": "zh-CN",
        })
        if isinstance(result, str):
            result = json.loads(result)
        route = result["routes"][0]
        geometry = route["geometry"]
        point_count = len(geometry.get("coordinates", []))
        if not 2 <= point_count <= 100000:
            raise ValueError("生成后的路线坐标数量超出地图支持范围：" + mode + " " + str(point_count))
        examples.append({"type": "Feature", "geometry": geometry, "properties": {
            "mode": mode, "distance_m": route["distance"], "duration_s": route["duration"], "locations": locations,
        }})
        print("离线算路", mode, route["distance"], "m", route["duration"], "s", "路线点", point_count, flush=True)
    save_json(region_dir / "sample-routes.geojson", {"type": "FeatureCollection", "features": examples})
    tile_count = len(graph_files)
    tile_bytes = sum(path.stat().st_size for path in graph_files)
    # 先释放本地算路器的瓦片映射，再把成功产物移至固定位置，避免 Windows 文件占用。
    del actor
    gc.collect()
    tiles.rename(final_tiles)
    (build_dir / "admin.sqlite").rename(region_dir / "admin.sqlite")
    config["mjolnir"]["tile_dir"] = str(final_tiles)
    config["mjolnir"]["admin"] = str(region_dir / "admin.sqlite")
    save_json(region_dir / "valhalla.json", config)
    extraction = json.loads(pbf.with_suffix(pbf.suffix + ".json").read_text(encoding="utf-8"))
    save_json(manifest_path, {
        "format": "quick3d-map-offline-routing-v1", "city": profile["name"], "city_id": city, "ready": True,
        "engine": "Valhalla", "engine_package": "pyvalhalla==3.9.3", "modes": ["auto", "pedestrian"],
        "pbf_sha256": file_digest(pbf), "extraction": extraction, "tile_count": tile_count,
        "tile_bytes": tile_bytes, "coordinates": "WGS84", "time_zone": "Asia/Shanghai",
        "limitations": profile["limitations"] + ["无实时交通", "离线算路限于提取区域", "时区数据库未打包，时间相关规则需另外评估"],
        "configuration": "valhalla.json", "license": "ODbL-1.0",
        "attribution": "OpenStreetMap contributors; source extracts provided by Geofabrik",
        "created_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
    })
    print(profile["name"], "驾车、步行离线路网已就绪", manifest_path, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--city", choices=("nanjing", "aksu"), default="nanjing")
    parser.add_argument("--phase", choices=("fetch", "extract", "build", "all"), default="all")
    parser.add_argument("--snapshot", default="261201")
    parser.add_argument("--margin-km", type=float, default=15.0)
    parser.add_argument("--workers", type=int, default=2)
    arguments = parser.parse_args()
    if not re.fullmatch(r"\d{6}", arguments.snapshot) or not 0 <= arguments.margin_km <= 50 or not 1 <= arguments.workers <= 8:
        parser.error("日期应为 YYMMDD，缓冲距离为 0–50 km，线程数为 1–8")
    source_dir = DATA_ROOT / "source"
    region_dir = DATA_ROOT / arguments.city
    source_dir.mkdir(parents=True, exist_ok=True)
    region_dir.mkdir(parents=True, exist_ok=True)
    sources_prefix = "sources-" if arguments.city == "nanjing" else "sources-" + arguments.city + "-"
    sources_path = source_dir / (sources_prefix + arguments.snapshot + ".json")
    if arguments.phase in ("fetch", "all"):
        sources = [download_source(CITY_PROFILES[arguments.city]["region"], arguments.snapshot, source_dir)]
        save_json(sources_path, sources)
    else:
        sources = json.loads(sources_path.read_text(encoding="utf-8"))
    pbf = region_dir / (arguments.city + "-routing.osm.pbf")
    if arguments.phase in ("extract", "all"):
        bounds = navigation_bounds(arguments.margin_km, arguments.city, source_dir / sources[0]["file"])
        paths = [extract_source(source, source_dir, bounds, region_dir, arguments.city) for source in sources]
        merge_extracts(paths, pbf, {"sources": sources, "bounds": bounds, "margin_km": arguments.margin_km})
    if arguments.phase in ("build", "all"):
        build_graph(region_dir, pbf, arguments.workers, arguments.city)


if __name__ == "__main__":
    main()
