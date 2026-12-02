"""通过标准输入、输出为桌面地图提供本地 Valhalla 算路，不监听网络端口。"""

import argparse
import json
import math
import os
from pathlib import Path
import sys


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
        manifest = json.loads((data / "manifest.json").read_text(encoding="utf-8"))
        if not manifest.get("ready"):
            raise ValueError("南京离线路网尚未生成完成")
        config = json.loads((data / "valhalla.json").read_text(encoding="utf-8"))
        # 数据包移动后使用实际目录重定位，忽略生成时写入的本机绝对路径。
        config["mjolnir"]["tile_dir"] = str(data / "tiles")
        config["mjolnir"]["tile_extract"] = ""
        config["mjolnir"]["admin"] = str(data / "admin.sqlite")
        actor = Actor(config)
        west, south, east, north = manifest["extraction"]["identity"]["bounds"]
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
                if not west <= longitude <= east or not south <= latitude <= north:
                    raise ValueError("起终点超出南京离线路网范围，请在南京区域选点")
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
                  "distance": route["distance"], "duration": route["duration"]})
        except Exception as error:
            send({"id": request_id, "error": "无法规划路线：" + str(error)})
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
