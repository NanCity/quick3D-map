TEMPLATE = app
TARGET = quick3D-map
QT += core gui widgets network positioning qml quick quickcontrols2 quick3d sql concurrent
CONFIG += c++17
CONFIG -= app_bundle
lessThan(QT_MAJOR_VERSION, 6):error("quick3D-map requires Qt 6.")
equals(PWD, OUT_PWD):error("Use a shadow build directory for quick3D-map.")
DEFINES += NOMINMAX
msvc:QMAKE_CXXFLAGS += /utf-8
INCLUDEPATH += $$PWD/src $$PWD/src/map

# 仅包含本项目源码；影像下载使用公开网络接口，不链接 QtLocation 或其私有模块。
SOURCES += \
    src/main.cc \
    src/PlaceSearch.cc \
    src/TileService.cc \
    src/CityDataPaths.cc \
    src/TerrainView.cc \
    src/CitySample.cc \
    src/SimulationTerrain.cc \
    src/map/ACFLyTerrainView.cc \
    src/map/ACFLyTerrainImagery.cc \
    src/map/ACFLyTerrainScene.cc \
    src/map/ACFLyTerrainSceneCache.cc \
    src/map/CityVectorData.cc \
    src/map/CityMvtData.cc \
    src/map/TerrainQuick3DGeometry.cc

HEADERS += \
    src/PlaceSearch.h \
    src/TileService.h \
    src/CityDataPaths.h \
    src/TerrainView.h \
    src/SimulationTerrain.h \
    src/map/ACFLyTerrainView.h \
    src/map/ACFLyTerrainImagery.h \
    src/map/ACFLyTerrainScene.h \
    src/map/ACFLyTerrainSceneCache.h \
    src/map/CityVectorData.h \
    src/map/CityMvtData.h \
    src/map/TerrainQuick3DGeometry.h

RESOURCES += resources.qrc
OTHER_FILES += README.md COPYING.md CONTRIBUTING.md tianditu.example.ini
OTHER_FILES += tools/requirements.txt \
    tools/convert_china_city_data.py tools/osm_features.py \
    tools/migrate_city_mvt.py tools/audit_city_mvt.py tools/download_city_terrain.py

# Qt Creator 构建时同步部署当前 Kit 的 Windows TLS 后端。
win32 {
    isEmpty(DESTDIR) {
        CONFIG(debug, debug|release): DESTDIR = $$OUT_PWD/debug
        else: DESTDIR = $$OUT_PWD/release
    }
    QUICK3D_TLS_DEST = $$shell_quote($$shell_path($$absolute_path($$DESTDIR/tls, $$OUT_PWD)))
    CONFIG(debug, debug|release): QUICK3D_TLS_PLUGIN = qschannelbackendd.dll
    else: QUICK3D_TLS_PLUGIN = qschannelbackend.dll
    QUICK3D_TLS_SOURCE = $$[QT_INSTALL_PLUGINS]/tls/$$QUICK3D_TLS_PLUGIN
    !exists($$QUICK3D_TLS_SOURCE):error("Missing Qt Schannel plugin: $$QUICK3D_TLS_SOURCE")
    QMAKE_POST_LINK += if not exist $$QUICK3D_TLS_DEST mkdir $$QUICK3D_TLS_DEST $$escape_expand(\\n\\t)
    QMAKE_POST_LINK += copy /Y $$shell_quote($$shell_path($$QUICK3D_TLS_SOURCE)) $$QUICK3D_TLS_DEST $$escape_expand(\\n\\t)
}
