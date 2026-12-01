# 南京、上海公开矢量数据

> 2026-11-30 清理记录：当前浏览只需城市目录中的 `features.sqlite`、`summary.json`，行政边界也继续保留。旧原始 PBF、打包 ZIP、重复 GeoJSON 分块和水域更新备份已删除；下文相应路径仅记录历史产物。重新生成时可使用保留在 `../china-city-data/source/` 的全国原始包，当前地图统一使用零高程平面。

这些文件来自 OpenStreetMap 社区数据，由 Geofabrik 提供，遵循 [ODbL 许可](https://www.openstreetmap.org/copyright)。数据时间为 2026-10-31 21:23:06 UTC（北京时间 2026-11-01 05:23:06）。它们不是政府测绘成果，建筑、树木和高度可能缺失或不准确。

单城市 ZIP 只包含对应城市的文件；江苏省原始包保存在本机 `source/`，不包含在南京 ZIP 内。

- `source/shanghai-261031.osm.pbf`：上海原始数据。
- `source/jiangsu-261031.osm.pbf`：江苏原始数据；南京矢量从此文件按南京市的 OSM 行政边界提取。
- `source/*.md5`：下载源提供的原始文件校验值。
- `nanjing/nanjing.osm.pbf`：从江苏包中选取南京边界内节点，并补齐关联要素得到的独立数据；跨界或关联成员可能在边界之外。没有边界内节点的跨界线可能不在此独立包中。分类矢量使用江苏原始包直接按几何与边界相交筛选。
- `shanghai/`、`nanjing/`：各市边界、分类矢量、空间索引和处理统计。

每个城市目录内：

- `boundary.geojson`：OSM 行政边界，非官方勘界成果。
- `features.sqlite`：自定义 SQLite 数据库（不是 GeoPackage），`features` 保存原始属性及完整 GeoJSON 几何，`feature_bounds` 是 RTree 空间索引。坐标系为 WGS84。
- `tiles/`：按要素包围盒中心分组的 GeoJSON 文件；跨分块或跨行政边界的要素保留完整几何。`tiles-index.json` 包含各文件的实际地理范围，查询时应使用该范围，而非假定要素已裁切到网格内。
- `summary.json`：分类数量、高度属性情况、几何错误和数据来源。原始数据中不能被面积组装器构成几何的关系可能未计入，原始 PBF 供复查。

分类包括 `buildings`（整体建筑）、`building_parts`（建筑分部）、`roads`（道路中心线）、`road_areas`（道路面）、`green_areas`（绿地）、`tree_points`（单树）和 `tree_rows`（树列）。同一地物可能属于多个分类，建筑分部可能与整体建筑重叠。`height` 和 `building:levels` 等属性保留原值，没有虚构缺失高度；统计中无法解析的高度不等于原始标签一定为空。树列是线，不代表已经生成逐棵树。

查询视野范围示例（`:west`、`:south`、`:east`、`:north` 为经纬度）：

```sql
SELECT f.feature_json
FROM feature_bounds b JOIN features f ON f.fid = b.fid
WHERE f.layer = 'buildings'
  AND b.min_lon <= :east AND b.max_lon >= :west
  AND b.min_lat <= :north AND b.max_lat >= :south;
```

重新构建程序后，在三维视图的“全市公开矢量”中选择上海或南京，再点击“加载全市数据”。程序从当前工作目录或程序目录的上级目录中查找本目录；找不到时选择对应城市的 `features.sqlite`。也可使用“选择城市数据库”手动指定，不能直接选择 ZIP 或 GeoJSON。

全市数据库按当前地形范围在后台查询并生成建筑、道路、绿地和树木；平移到新地形范围后重新查询，密集区域有数量上限并在场景状态中提示。树列上的树按线生成，属于示意位置；建筑整体和分部可能重叠。高程和卫星影像继续使用程序已有来源，需覆盖当前区域。退出全市模式会恢复之前的位置、相机和地物来源。

单城市 ZIP 中的说明随打包时间保存；以本目录中的本说明和程序当前版本为准。现有建筑 GeoJSON 导入器有单文件大小、要素数量和几何校验限制，不能保证每个分块都可直接导入。
