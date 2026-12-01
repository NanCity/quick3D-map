# quick3D-map

阿克苏 / 南京的浏览器演示使用独立的 WebAssembly 入口，构建、数据范围与 GitHub Pages 发布说明见 [`web/README.md`](web/README.md)。

本项目从个人测试项目中分离，保留独立的 Qt Quick 3D 地图功能。地图地物数据来自 OpenStreetMap（OSM），使用 MVT 格式存储，整体流程为：

`OSM PBF → 城市数据提取 → MVT 压缩存储 → Quick 3D 生成三维模型`

项目不附带 HGT 高程文件，原全国下载方案预计约需 28 GB 磁盘空间，实际占用取决于范围和分辨率。当前地图采用零高程平面；高程来源、下载与续传方法见下文“可选 HGT 下载”。

## 获取地图数据

`exports` 仅提交地图运行所需的 702 套城市数据、元数据和来源说明；备份、分析文件、日志及中间产物保留在本机。SQLite 索引和 MVT 数据包使用 Git LFS 保存。获取仓库时需要安装 Git LFS；在仓库目录中执行：

```powershell
git lfs install
git lfs pull
```

需取得实际的大文件内容后再运行地图，只有 LFS 指针文件时无法读取城市数据。当前导出目录约 3.70 GiB，下载时需预留相应磁盘空间。

## 打开与构建

使用 Qt Creator 打开 `quick3D-map.pro`，选择 Qt 6 的桌面 Kit 和独立构建目录。建议使用原工程的 Qt 6.11.1 / MSVC 2022 x64 Kit，构建目录可设为本目录下的 `build-release`。需要这些模块：Core、Gui、Widgets（数据库选择对话框）、Network、Positioning、Qml、Quick、QuickControls2、Quick3D、Sql、Concurrent。

在已初始化 MSVC x64 环境的终端中，也可执行：

```bat
mkdir build-release
cd build-release
C:\Qt6\6.11.1\msvc2022_64\bin\qmake.exe ..\quick3D-map.pro CONFIG+=release
nmake
C:\Qt6\6.11.1\msvc2022_64\bin\windeployqt.exe --release --qmldir ..\qml release\quick3D-map.exe
```

Windows 工程在链接后复制当前 Kit 对应的 Schannel TLS 插件。分发时保留完整部署目录，包括 Quick3D QML 模块、TLS 和 SQLite 插件，目标机器需要对应的 MSVC 运行库。不要复用原工程的构建目录或 `.pro.user` 文件。

## 城市数据

已提供的全国城市数据位于 `exports`。新增地区需先将 OSM PBF 提取为中间 SQLite，再转换为 MVT；具体命令见下文“独立 PBF 导入”和“MVT 转换与校验”。

可通过侧栏“选择城市数据库…”打开已有的 `features.mvt.sqlite` 索引，或按原有布局放置数据：

```text
quick3D-map/
  exports/
    china-city-data/databases/<城市目录>/metadata.json
    china-city-data/databases/<城市目录>/features.mvt.sqlite
    china-city-data/databases/<城市目录>/features.mvtpack
    china-city-data/databases/<城市目录>/features.mvt.json
    full-city-data/<城市目录>/...
    geofabrik-city-data/databases/<城市目录>/...
```

城市列表和地名查询共用目录解析；默认从工作目录、程序目录向上查找以上布局。当前仓库内构建可发现父目录已有的数据。单独搬走项目时，需要同时放置数据，或显式设置 `QUICK3D_MAP_DATA_ROOT` 为包含 `exports` 的目录。例如复用当前 MapViewer 的已有数据：

```powershell
$env:QUICK3D_MAP_DATA_ROOT = 'E:\NanCy\MapViewer'
.\build-release\release\quick3D-map.exe
```

每座城市需保留完整的 `metadata.json`、MVT 索引、数据包与完成清单，不能只复制 SQLite 文件。沿用当前工程的 `mapviewer-mvt-pack-v1` 格式；不支持旧 `features.sqlite` 或 MBTiles。`full-city-data` 和 `geofabrik-city-data` 中的城市同样需要已转换的完整 MVT 数据。

指定数据根目录后不回退其他目录。未找到城市库时仍能显示零高程平面和执行天地图联网搜索，但不会生成缺失的建筑。手动选择索引可显示目录外的城市包；离线名称自动查询按 `china-city-data/databases` 布局发现名称库。

## 天地图查询与配置

保留原 `PlaceSearch` 的全国查询、行政区建议、结果去重、取消、超时、节流、过期请求隔离与持久搜索缓存。查询地址为 `https://api.tianditu.gov.cn/v2/search`，Key 从本机配置读取，不保存在源码中。查询需要该 Key 具备地名搜索 V2 权限；网络错误通过候选窗口状态显示。

### 配置本机 Key

在项目根目录或程序旁创建 `tianditu.local.ini`，填写自己的 Key：

```ini
[tianditu]
key=你的天地图Key
```

程序从当前工作目录开始向上最多检查 7 个目录，再从程序目录开始做同样检查，使用首先找到的 `tianditu.local.ini`。项目内的构建目录通常可以找到根目录配置；独立部署时可把配置放在 EXE 旁。

如果保留 `local.ini` 这样的自定义文件名，需要显式指定路径，程序不会自动查找它。例如在项目根目录的 PowerShell 中设置：

```powershell
$env:QUICK3D_MAP_TIANDITU_CONFIG = (Resolve-Path .\local.ini).Path
```

然后从这个终端启动程序。也可直接设置当前终端会话的 Key：

```powershell
$env:QUICK3D_MAP_TIANDITU_KEY = '你的天地图Key'
```

读取优先级如下：

1. 非空环境变量 `QUICK3D_MAP_TIANDITU_KEY`。
2. 环境变量 `QUICK3D_MAP_TIANDITU_CONFIG` 指定的 INI 文件，读取 `[tianditu]` 下的 `key`；指定后不会回退到默认文件。
3. 自动查找的 `tianditu.local.ini`，同样读取 `[tianditu]` 下的 `key`。

`tianditu.local.ini` 和根目录的 `local.ini` 均已加入 Git 忽略规则，实际 Key 不上传到仓库。修改配置后重启程序，无需重新编译。未提供有效 Key 时，联网地名搜索不可用；地图数据与离线名称查询仍按已有本地数据工作。

## 地图数据工具

数据工具位于 `tools/`，可随本项目独立使用。运行地图查看器无需安装 Python 依赖；新增或转换数据时再准备以下环境。

默认数据位置以本项目为根；显式参数中的相对路径相对于当前工作目录。以下命令均从 `quick3D-map` 根目录执行。

| 文件 | 用途 |
| --- | --- |
| [`tools/convert_china_city_data.py`](tools/convert_china_city_data.py) | OSM PBF → 中间 SQLite 和城市元数据 |
| [`tools/osm_features.py`](tools/osm_features.py) | 共用地物分类与建筑高度字段判断 |
| [`tools/migrate_city_mvt.py`](tools/migrate_city_mvt.py) | 中间 SQLite → MVT 包与索引 |
| [`tools/audit_city_mvt.py`](tools/audit_city_mvt.py) | 包、索引、要素编号及校验值检查 |
| [`tools/download_city_terrain.py`](tools/download_city_terrain.py) | 按经纬度范围下载、校验和续传 HGT |

### 准备 Python 环境

```powershell
python -m venv .venv-data
.\.venv-data\Scripts\python.exe -m pip install -r tools\requirements.txt
```

PBF 提取使用 osmium、Shapely >= 2.0，HGT 校验使用 numpy；MVT 转换与校验仅依赖 Python 标准库。安装结果取决于 Python 版本和平台对应的依赖发行包。

### 独立 PBF 导入

输入为原始 OSM `.osm.pbf`，应包含地物关系、道路及所需节点。假定该 PBF 已覆盖目标南京区域：

```powershell
.\.venv-data\Scripts\python.exe tools\convert_china_city_data.py `
  --source-pbf "D:/地图数据/nanjing.osm.pbf" `
  --city import-nanjing --name "南京市" `
  --center 118.7841 32.0417 `
  --output-root "exports/china-city-data/databases" --terrain-mode flat
```

- `--city` 是新目录编号，仅允许字母、数字、下划线和连字符。已有不同数据会拒绝覆盖。
- `--name` 是显示名称，并启用不依赖历史城市清单的独立导入模式。
- `--center` 是初始定位的经度、纬度，不能用来限定提取范围。
- 未指定 `--boundary` 时处理整份 PBF。省级 PBF 不会根据名称自动裁出某座城市。
- 若需裁选，可先提供裁切后的 PBF，或增加 `--boundary "D:/地图数据/nanjing.geojson"`。GeoJSON 应为 geometry 是 Polygon/MultiPolygon 的单个 Feature。OSM 行政边界文件则还需 `--relation` 指定关系编号。与边界相交的地物保留完整轮廓，不在边界切断几何。

历史清单模式仍保留，但需自行恢复完整城市索引和行政边界。复制 MVT 数据不能恢复这些生产资料。

### MVT 转换与校验

```powershell
.\.venv-data\Scripts\python.exe tools\migrate_city_mvt.py `
  --root "exports/china-city-data/databases" --city import-nanjing --workers 1

.\.venv-data\Scripts\python.exe tools\audit_city_mvt.py `
  --root "exports/china-city-data/databases" --city import-nanjing --expected 1 --workers 1
```

`--root` 是包含城市目录的根目录，`--city` 是其中的编号。校验报告默认写入 `exports/mvt-audit.json`，可通过 `--report` 修改。默认保留中间 SQLite，便于追溯；`--delete-old` 是显式清理选项，仅允许清理本项目内通过校验的固定旧库文件。

完成后，按上文“城市数据”的布局保留 MVT 三件套和 `metadata.json`。生成的 `features.sqlite` 是中间结果，查看器不读取。刷新城市列表，或手动选择 `features.mvt.sqlite`，通常无需重新编译。

输出文件不完整或来源改变时会拒绝覆盖；应先检查结果，或改用新编号/输出目录。

### 可选 HGT 下载

HGT 与 PBF/MVT 分开准备，下载后不会自动改变当前查看器的零高程模式。

先按经纬度矩形规划，例如南京附近。参数顺序为西经度、南纬度、东经度、北纬度：

```powershell
.\.venv-data\Scripts\python.exe tools\download_city_terrain.py `
  --bbox 118.5 31.8 119.1 32.3 --margin-meters 10000 --plan-only
```

然后下载；中断后也用同一命令继续：

```powershell
.\.venv-data\Scripts\python.exe tools\download_city_terrain.py --reuse-plan --workers 4
```

默认 HGT 保存到 `exports/terrain-cache`，计划、来源和进度保存到 `exports/terrain`。可用 `--cache-dir`、`--state-dir` 指定其他目录，续传必须保持对应目录一致。下载器沿用 Windows 文件锁，防止相同状态目录的任务争写。

跨日期变更线的范围需拆开，并使用不同状态目录。数据来自 Mapzen Terrain Tiles / Skadi，保留瓦片来源记录及以下署名：

- [数据登记](https://registry.opendata.aws/terrain-tiles/)
- [数据格式](https://github.com/tilezen/joerd/blob/master/docs/formats.md)
- [来源与署名](https://github.com/tilezen/joerd/blob/master/docs/attribution.md)
