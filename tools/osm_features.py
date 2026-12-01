"""OSM 地物分类与建筑高度属性判断，供独立 PBF 导入复用。"""

import re


GREEN_LANDUSE = {"forest", "grass", "meadow", "village_green", "recreation_ground", "orchard", "allotments"}
GREEN_LEISURE = {"park", "garden", "recreation_ground", "nature_reserve", "golf_course"}
GREEN_NATURAL = {"wood", "scrub", "grassland", "heath"}
WATERWAYS = {"river", "stream", "canal", "ditch", "drain"}
WATER_DATA_VERSION = 1
HEIGHT = re.compile(r"^\s*([0-9]+(?:\.[0-9]+)?)\s*(m|ft|')?\s*$", re.I)


def height_quality(tags):
    height = HEIGHT.fullmatch(tags.get("height", ""))
    meters = float(height.group(1)) * (.3048 if (height.group(2) or "").lower() in ("ft", "'") else 1) if height else 0
    if height and 0 < meters <= 1000:
        return "height"
    try:
        levels = int(tags.get("building:levels", ""))
        if 0 < levels <= 200:
            return "levels"
    except ValueError:
        pass
    return "missing_or_unparseable"


def layers_for(element):
    tags = element.tags
    layers = []
    if element.is_node():
        if tags.get("natural") == "tree":
            layers.append("tree_points")
    elif element.is_way():
        # 河流中心线独立保存；没有岸线时仍可显示走向，不把中心线推测为真实河宽。
        if tags.get("waterway") in WATERWAYS and tags.get("area") != "yes":
            layers.append("waterways")
        if tags.get("highway") and tags.get("area") != "yes":
            layers.append("roads")
        if tags.get("natural") == "tree_row":
            layers.append("tree_rows")
    elif element.is_area():
        if tags.get("building") not in (None, "no"):
            layers.append("buildings")
        if tags.get("building:part") not in (None, "no"):
            layers.append("building_parts")
        # 水域独立入库；湖泊、池塘及河面不再因附带公园标签而被重复当作绿地。
        water = (tags.get("natural") == "water" or tags.get("landuse") == "reservoir"
                 or tags.get("waterway") == "riverbank")
        if water:
            layers.append("water_areas")
        if not water and (tags.get("landuse") in GREEN_LANDUSE or tags.get("leisure") in GREEN_LEISURE
                or tags.get("natural") in GREEN_NATURAL):
            layers.append("green_areas")
        if tags.get("highway") and tags.get("area") == "yes":
            layers.append("road_areas")
    return layers
