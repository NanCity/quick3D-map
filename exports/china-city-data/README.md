# 全国城市公开矢量数据

> 2026-11-30 清理记录：当前程序按城市读取 `databases/` 中的 SQLite 和元数据，统一使用零高程平面。保留两份全国原始 PBF、校验文件、行政边界和工具环境；已删除城市 PBF 分包、重编号副本、ID 映射、失败的部分数据库及旧高程下载记录。下文的分包和编号说明是生成历史，不代表这些中间文件仍存在。元数据中的旧 `source` 路径只记录转换来源；浏览数据库不读取该路径，重新转换或补充水域前需重新准备相应输入。详细清理与保留文件哈希见 `../cleanup-20261130.json`。

来源是 [Geofabrik 中国区域](https://download.geofabrik.de/asia/china.html)及其[台湾地区](https://download.geofabrik.de/asia/taiwan.html) OpenStreetMap 数据，原始数据时间均为 2026-11-01 21:21:36 UTC（北京时间 2026-11-02 05:21:36），适用 [ODbL](https://www.openstreetmap.org/copyright)。这是用于构建三维场景的公开矢量原始数据，不是现成的三维模型；建筑高度、树木和其他属性可能缺失。

- `source/china-261101.osm.pbf` 和 `source/taiwan-261101.osm.pbf`：按数据源区域划分的原始包，与相应 `.md5` 校验值匹配。
- `cities/beijing`、`shanghai`、`tianjin`、`chongqing`、`hong-kong`、`macau`：数据源直接提供的区域原始包，各自通过 `.md5` 校验。
- `boundaries/taiwan-city-index.csv`：台湾市县边界名称、OSM 关系 ID 和分包文件名。`cities/taiwan` 下为已成功拆分的包。
- `boundaries/tw-2127079.osm`：通过 OSM API 单独补取的高雄市边界关系，边界获取时间为 2026-11-02；相应分包仍以 2026-11-01 的台湾地区原始数据为输入，原始包覆盖之外的区域不保证有数据。
- `boundaries/china-prefecture-admin.geojson`：由全国原始包中行政级别为 5 的行政关系导出，包含部分非行政要素，后续必须按属性筛选；未能组装成面的边界不在其中。
- `boundaries/china-prefecture-index.csv`：已导出且带名称的行政边界与目标分包文件名。只有 `cities/prefectures/` 中实际存在的文件才表示相应分包已完成。
- `boundaries/china-boundary-missing.csv`：源包中存在行政关系但初次未能导出完整几何的地区；已补充的项目可在补充索引中查到。其中也可能包含与源包范围相交的境外关系，不能直接视作中国城市清单。
- `boundaries/china-supplement-index.csv`：从 OSM API 补取的部分边界及相应目标分包；这些边界获取于 2026-11-02，地物仍来自 2026-11-01 的全国源包。目标文件实际出现后才表示该分包已完成。
- `boundaries/county-city-candidates.csv`：OSM 行政级别为 6、名称或中文别名以“市”结尾的候选关系；该条件可能包含与全国源包边缘相交的邻境地区，不能作为官方中国城市名录。
- `boundaries/county-city-index.csv`：上述候选中可组装边界的分包索引；`cities/county-cities/` 下仅已出现的文件表示该分包已完成。`county-city-boundaries-missing.csv` 保存初次未组装成功的关系，已补充的项目另见补充索引。
- `boundaries/county-city-supplement-index.csv`：单独补充的县级市边界，地物仍来自全国原始包。补取边界的时间与原始包可能不同。
- `cities/by-name/`：已整理分包的名称入口，文件名包含城市或地区名称及 OSM 行政关系 ID。这些文件与对应分包是硬链接，共享同一份内容。

为了节省城市裁切的内存，台湾市县分包中的**节点 ID 已重新编号**，道路及关系 ID 沿用原始编号；`taiwan-node-map/node.idx` 保存旧 ID 到新 ID 的映射，原始 PBF 保持不变。不得将重新编号的数据上传至 OpenStreetMap。其他处理副本及分包如有重新编号，必须保留相应映射并注明其范围。

全国地级分包使用的 `source/china-reindexed.osm.pbf` 重新编号了节点和道路，关系 ID 保持原值；映射保存在 `china-id-map/`。要查看映射，可使用同目录工具中的 Osmium `renumber --show-index node` 或 `--show-index way` 并指定相应索引目录。

使用 Osmium `smart` 策略时，完整保留被选中道路的节点和符合条件的多边形关系；其他类型的关系不保证完整。跨边界要素可能延伸到边界外，没有区域内节点的跨界要素也可能遗漏。市县边界来自 OSM，并非官方勘界结果；边界缺失、无效或行政级别不一致时，不能认为已覆盖所有城市。部分地级包和县级市包有重叠，不应作为互不重复的全国地物总数相加。

当前程序只直接支持已处理成 `features.sqlite` 的南京和上海示例；此目录中的 PBF 暂不能直接作为城市 SQLite 在三维视图中选择。需要进一步转换、按行政区域确认并接入城市选择后才能使用。

本次生成的 342 个地级及补充区域包、399 个县级市候选包、22 个台湾市县包均已执行 Osmium 道路节点引用检查，没有发现道路引用缺失的节点；另有 6 个来自 Geofabrik 的独立区域原始包。`cities/by-name/` 共 769 个名称入口。地区之间存在层级和边界重叠，不能将这些数量视作互不重复的城市数量或官方城市清单。校验仅说明道路节点引用情况，不代表所有关系完整，也不代表现实地物、高度或高程齐全。
