# 阿克苏 / 南京 WebAssembly 演示

复用项目的 Qt Quick 3D 几何、材质和相机，默认打开阿克苏市，可以切换南京市。
网页包含两城的离线 MVT 矢量数据，不调用第三方地图、卫星影像或地名搜索接口，不需要天地图 Key。
首次打开仍需要网络下载程序和约 34.9 MiB 城市数据；不承诺断网后重新打开网页可用。
城市切换直接读取已下载到浏览器虚拟文件系统的数据，不再下载全国数据。
默认显示地标、道路及有名称的建筑、绿地标注，可通过“地图标注”开关隐藏。标注随相机移动、缩放和图层开关更新，并避让相邻文字及浮动控件；没有名称的地物不生成虚构标注。

## 构建

需要 Qt 6.11.1 的 WebAssembly multi-threaded Kit、同版本桌面主机工具、Emscripten 4.0.7、CMake、Ninja 和 Python 3。
WASM 安装模块：qtbase、qtdeclarative、qtsvg、qtshadertools、qtquick3d。Qt Quick 3D 的其他导入工具可能还依赖 qtquicktimeline。
桌面的 `.pro` 构建不变；网页版使用 `web/CMakeLists.txt`。

在已配置 Emscripten 环境的终端执行，替换实际路径：

```powershell
cmake -S web -B build-web -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_TOOLCHAIN_FILE=C:/Qt6/6.11.1/wasm_multithread/lib/cmake/Qt6/qt.toolchain.cmake `
  -DQT_HOST_PATH=C:/Qt6/6.11.1/msvc2022_64
cmake --build build-web --parallel 4
python tools/package_web_demo.py --build build-web --output build-pages
```

也可以在允许运行本地 PowerShell 脚本的终端调用 `web/build.ps1`，传入 `-QtWasmPath`、`-QtHostPath` 和 `-EmsdkPath`。

构建前，`prepare_aksu_demo.py` 对两城的包哈希、长度和只读 SQLite 索引做校验，移除公开元数据中的本机路径。
源文件必须是真实的 Git LFS 对象，不能是指针。需要的源数据只有：

- `exports/china-city-data/databases/county-2748928/` 的 MVT 三件套及 `metadata.json`。
- `exports/full-city-data/nanjing/` 的 MVT 三件套及 `summary.json`。

网页目标使用独立的 `compat/GeoCoordinate.h` 实现地图所需坐标值、有效性和球面距离计算，避免依赖 WASM 官方包未提供的 Qt Positioning 模块。它不是完整 Qt Positioning 替代品，也不提供设备定位；桌面目标不使用此适配。

## 预览与发布

用任意静态服务器托管 `build-pages`。例如：

```powershell
python tools/serve_web_demo.py --directory build-pages
```

浏览器访问 `http://localhost:8765/`。远端站点必须使用 HTTPS，并支持 WebGL 2、WebAssembly 多线程和 Service Worker。
GitHub Pages 无法直接设置自定义 COOP/COEP 响应头，`coi-serviceworker.js` 仅在项目 URL 作用域内补齐响应头，首次进入会自动重载一次。
Service Worker 不缓存文件、不调用外部接口；不支持 Service Worker 或禁止站点存储的环境会显示错误及重试按钮。

发布目录为 `build-pages`，只包含静态网页、WASM 运行文件以及阿克苏和南京的数据。
发布到 `gh-pages` 分支时必须使用普通 Git 文件，不要套用源码分支 `exports` 下的 LFS 规则。
仓库的 Pages 来源设为 GitHub Actions；在默认分支运行 `Deploy city demo to GitHub Pages` 工作流，将 `gh-pages` 分支内容上传为 Pages artifact 并发布。
源码分支与发布分支分开维护：修改源码后重新构建、更新 `gh-pages`，再运行发布工作流。

页面保留 © OpenStreetMap contributors 署名，数据使用 ODbL-1.0。
发布目录 `data/aksu-offline.zip`、`data/nanjing-offline.zip` 提供两城的原格式离线数据下载，`data/aksu/`、`data/nanjing/` 保留公开元数据及来源说明。
建筑高度包含估算值，地面为零高程平面；地图覆盖范围和完整程度取决于现有 OSM 数据。
