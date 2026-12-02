"""通过标准输入、输出为桌面地图提供本地 Valhalla 算路，不监听网络端口。"""

import argparse
import json
import math
import os
from pathlib import Path
import sys


def discover_packages(data):
    folders = [data] if (data / "manifest.json").is_file() else sorted(path for path in data.iterdir() if path.is_dir())
    packages = []
    for folder in folders:
        manifest_path = folder / "manifest.json"
        if not manifest_path.is_file():
            continue
        try:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            bounds = manifest["extraction"]["identity"]["bounds"]
            if not manifest.get("ready") or not (folder / "valhalla.json").is_file() or not (folder / "tiles").is_dir():
                continue
            if (len(bounds) != 4 or not all(isinstance(value, (int, float)) and math.isfinite(value) for value in bounds)
                    or not -180 <= bounds[0] < bounds[2] <= 180 or not -90 <= bounds[1] < bounds[3] <= 90):
                continue
            packages.append({"folder": folder, "city": manifest["city"], "bounds": bounds})
        except (ValueError, KeyError, OSError):
            continue
    # 同城优先小包；跨城自动落到同时覆盖两点的连续省域包。
    packages.sort(key=lambda package: (package["bounds"][2] - package["bounds"][0])
                  * (package["bounds"][3] - package["bounds"][1]))
    return packages


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", required=True, type=Path)
    arguments = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    sys.path.insert(0, str(root / "build-tools/navigation"))
    # 原生引擎也会直接写 stdout；复制协议句柄后将日志统一送至 stderr，避免污染 JSON 行。
    protocol = os.fdopen(os.dup(sys.stdout.fileno()), "w", encoding="utf-8", buffering=1)
    os.dup2(sys.stderr.fileno(), sys.stdout.fileno())

    def send(payload):
        protocol.write(json.dumps(payload, ensure_ascii=False, allow_nan=False) + "\n")
        protocol.flush()

    try:
        from valhalla import Actor

        data = arguments.data.resolve(strict=True)
        packages = discover_packages(data)
        if not packages:
            raise ValueError("没有生成完成的城市离线路网")
        actor = None
        active_folder = None
    except Exception as error:
        send({"fatal": True, "error": "离线引擎初始化失败：" + str(error)})
        return 1

    for line in sys.stdin:
        request_id = None
        try:
            if len(line) > 65536:
                raise ValueError("算路请求过长")
            request = json.loads(line)
            request_id = request["id"]
            # 生成完成的路网在下一次规划即可发现，下载或构建中的半成品没有 ready 清单。
            packages = discover_packages(data)
            mode = request["mode"]
            if mode not in ("auto", "pedestrian"):
                raise ValueError("仅支持驾车或步行")
            locations = request["locations"]
            if len(locations) != 2:
                raise ValueError("请设置起点和终点")
            for location in locations:
                latitude, longitude = float(location["lat"]), float(location["lon"])
                if not all(math.isfinite(value) for value in (latitude, longitude)):
                    raise ValueError("地点坐标无效")
                if not -90 <= latitude <= 90 or not -180 <= longitude <= 180:
                    raise ValueError("地点坐标超出经纬度范围")

            def covers(package, location):
                west, south, east, north = package["bounds"]
                return west <= float(location["lon"]) <= east and south <= float(location["lat"]) <= north

            selected = next((package for package in packages if all(covers(package, point) for point in locations)), None)
            if selected is None:
                starts = [package["city"] for package in packages if covers(package, locations[0])]
                ends = [package["city"] for package in packages if covers(package, locations[1])]
                if starts and ends:
                    raise ValueError("、".join(starts) + "与" + "、".join(ends)
                                     + "的城市路网不连通，需要补齐沿途道路数据后才能跨城导航")
                raise ValueError("起终点超出已下载路网范围，当前支持：" + "、".join(package["city"] for package in packages))
            if active_folder != selected["folder"]:
                # 只保留当前城市的算路器，切城时释放旧瓦片缓存，避免常驻两份图的内存。
                actor = None
                active_folder = None
                config = json.loads((selected["folder"] / "valhalla.json").read_text(encoding="utf-8"))
                config["mjolnir"]["tile_dir"] = str(selected["folder"] / "tiles")
                config["mjolnir"]["tile_extract"] = ""
                config["mjolnir"]["admin"] = str(selected["folder"] / "admin.sqlite")
                actor = Actor(config)
                active_folder = selected["folder"]
            if mode == "pedestrian":
                first, second = locations
                latitude_a, latitude_b = math.radians(float(first["lat"])), math.radians(float(second["lat"]))
                delta_lon = math.radians(float(second["lon"]) - float(first["lon"]))
                haversine = math.sin((latitude_b - latitude_a) / 2) ** 2 + math.cos(latitude_a) * math.cos(latitude_b) * math.sin(delta_lon / 2) ** 2
                direct_distance = 12742014.4 * math.asin(math.sqrt(min(1.0, max(0.0, haversine))))
                limit = config.get("service_limits", {}).get("pedestrian", {}).get("max_distance", 250000)
                if direct_distance > limit:
                    raise ValueError(f"步行路线超出 {limit / 1000:g} 公里的距离限制，跨省长途请切换驾车")
            result = actor.route({
                "locations": locations, "costing": mode, "format": "osrm",
                "shape_format": "geojson", "language": "zh-CN",
                "directions_options": {"units": "kilometers"},
            })
            if isinstance(result, str):
                result = json.loads(result)
            route = result["routes"][0]
            coordinates = route["geometry"]["coordinates"]
            if not 2 <= len(coordinates) <= 100000:
                raise ValueError("路线坐标数量异常")
            send({"id": request_id, "coordinates": coordinates,
                  "city": selected["city"], "distance": route["distance"], "duration": route["duration"]})
        except Exception as error:
            send({"id": request_id, "error": "无法规划路线：" + str(error)})
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
