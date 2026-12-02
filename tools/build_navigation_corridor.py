"""准备南京至阿克苏的连续省域路网，保留现有两城的 3D 显示数据。"""

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import json

from build_nanjing_navigation import DATA_ROOT, build_graph, download_source, file_digest, merge_extracts, save_json


REGIONS = ("jiangsu", "shandong", "henan", "shaanxi", "ningxia", "gansu", "xinjiang")
FILTER_POLICY = "highways-ferries-restrictions-admin-v1"


def filter_roads(source, source_dir, output_dir):
    import osmium

    original = source_dir / source["file"]
    output = output_dir / (source["region"] + "-roads.osm.pbf")
    sidecar = output.with_suffix(output.suffix + ".json")
    identity = {"source_sha256": source["sha256"], "filter": FILTER_POLICY}
    if output.exists():
        if sidecar.is_file() and json.loads(sidecar.read_text(encoding="utf-8")) == identity:
            print("复用道路提取", output.name, flush=True)
            return output
        raise ValueError("已有道路提取来源不匹配，拒绝覆盖：" + str(output))
    temporary = output.with_name(output.stem + ".part.osm.pbf")
    counts = {"ways": 0, "restrictions": 0, "administrative_relations": 0}
    print("提取道路与通行限制", original.name, flush=True)
    # 原始节点标签必须保留，限行闸门、路障、路口信号等信息与道路连接同样重要。
    # 一次选择完整省域道路，不按城市裁断；随后统一去重并构建跨省连接和捷径。
    with osmium.BackReferenceWriter(str(temporary), str(original), overwrite=True,
                                    remove_tags=False, relation_depth=2) as writer:
        for item in osmium.FileProcessor(str(original), osmium.osm.WAY | osmium.osm.RELATION):
            if item.is_way():
                if "highway" in item.tags or item.tags.get("route", "") in ("ferry", "shuttle_train"):
                    writer.add_way(item)
                    counts["ways"] += 1
            else:
                kind = item.tags.get("type", "")
                restriction = kind == "restriction" or kind.startswith("restriction:")
                administrative = kind == "boundary" and item.tags.get("admin_level", "") in ("2", "4")
                ferry = kind == "route" and item.tags.get("route", "") in ("ferry", "shuttle_train")
                if restriction or administrative or ferry:
                    writer.add_relation(item)
                    counts["restrictions"] += int(restriction)
                    counts["administrative_relations"] += int(administrative)
    temporary.replace(output)
    save_json(sidecar, identity)
    print("道路提取完成", output.name, counts, "字节", output.stat().st_size, flush=True)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--phase", choices=("fetch", "extract", "build", "all"), default="all")
    parser.add_argument("--snapshot", default="261201")
    parser.add_argument("--workers", type=int, default=1)
    parser.add_argument("--download-workers", type=int, default=3)
    arguments = parser.parse_args()
    if len(arguments.snapshot) != 6 or not arguments.snapshot.isascii() or not arguments.snapshot.isdigit():
        parser.error("日期应为 YYMMDD")
    if not 1 <= arguments.workers <= 8 or not 1 <= arguments.download_workers <= 4:
        parser.error("生成线程为 1–8，下载线程为 1–4")
    source_dir = DATA_ROOT / "source"
    region_dir = DATA_ROOT / "nanjing-aksu"
    source_dir.mkdir(parents=True, exist_ok=True)
    region_dir.mkdir(parents=True, exist_ok=True)
    sources_path = source_dir / ("sources-nanjing-aksu-" + arguments.snapshot + ".json")
    if arguments.phase in ("fetch", "all"):
        completed = {}
        # 省份间互不写同一文件；先下载最大的陕西，已校验的江苏、新疆来源继续复用。
        order = ("shaanxi", "shandong", "henan", "gansu", "ningxia", "jiangsu", "xinjiang")
        with ThreadPoolExecutor(max_workers=arguments.download_workers) as pool:
            futures = {pool.submit(download_source, region, arguments.snapshot, source_dir): region for region in order}
            for future in as_completed(futures):
                region = futures[future]
                completed[region] = future.result()
                save_json(source_dir / (region + "-" + arguments.snapshot + ".json"), completed[region])
        sources = [completed[region] for region in REGIONS]
        save_json(sources_path, sources)
    else:
        sources = json.loads(sources_path.read_text(encoding="utf-8"))
    if [source["region"] for source in sources] != list(REGIONS):
        raise ValueError("连续路网来源清单与既定省份不匹配")
    pbf = region_dir / "nanjing-aksu-routing.osm.pbf"
    if arguments.phase in ("extract", "all"):
        paths = [filter_roads(source, source_dir, region_dir) for source in sources]
        merge_extracts(paths, pbf, {
            "sources": sources, "regions": list(REGIONS), "filter": FILTER_POLICY,
            "bounds": [73.0, 30.0, 123.0, 50.0], "coverage_kind": "province_union",
        })
    if arguments.phase in ("build", "all"):
        build_graph(region_dir, pbf, arguments.workers, "nanjing-aksu")


if __name__ == "__main__":
    main()
