cmake_minimum_required(VERSION 3.22)
project(aksu_demo LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 6.11 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 Quick3D Sql Concurrent)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
qt_standard_project_setup()

set(MAP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(AKSU_CITY_DATA_DIR "${MAP_ROOT}/exports/china-city-data/databases/county-2748928" CACHE PATH "Aksu source data")
set(NANJING_CITY_DATA_DIR "${MAP_ROOT}/exports/full-city-data/nanjing" CACHE PATH "Nanjing source data")
execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${MAP_ROOT}/tools/prepare_aksu_demo.py"
        --source "${AKSU_CITY_DATA_DIR}" --nanjing-source "${NANJING_CITY_DATA_DIR}"
        --output "${CMAKE_CURRENT_BINARY_DIR}/city-data"
    COMMAND_ERROR_IS_FATAL ANY
)

qt_add_executable(aksu
    main.cc AksuCityView.cc AksuCityView.h compat/GeoCoordinate.h
    "${MAP_ROOT}/src/TileService.cc"
    "${MAP_ROOT}/src/SimulationTerrain.cc"
    "${MAP_ROOT}/src/map/TerrainMapView.cc"
    "${MAP_ROOT}/src/map/TerrainImagery.cc"
    "${MAP_ROOT}/src/map/TerrainScene.cc"
    "${MAP_ROOT}/src/map/TerrainSceneCache.cc"
    "${MAP_ROOT}/src/map/CityVectorData.cc"
    "${MAP_ROOT}/src/map/CityMvtData.cc"
    "${MAP_ROOT}/src/map/TerrainQuick3DGeometry.cc"
)
target_include_directories(aksu BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/compat" "${MAP_ROOT}/src" "${MAP_ROOT}/src/map")
target_link_libraries(aksu PRIVATE Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Quick3D Qt6::Sql Qt6::Concurrent)
qt_import_plugins(aksu INCLUDE Qt6::QSQLiteDriverPlugin)
qt_add_resources(aksu web_qml PREFIX "/qml" FILES Aksu.qml CityLabels.qml)
qt_add_resources(aksu web_font PREFIX "/" FILES fonts/CityDemoSC-Regular.ttf fonts/CityDemoArabic-Regular.ttf)
qt_add_resources(aksu shared_qml PREFIX "/" BASE "${MAP_ROOT}" FILES
    "${MAP_ROOT}/qml/TerrainScene3D.qml"
    "${MAP_ROOT}/qml/NavigationScene.qml"
    "${MAP_ROOT}/qml/TerrainSurfaceMaterial.qml"
    "${MAP_ROOT}/qml/shaders/terrain.vert"
    "${MAP_ROOT}/qml/shaders/terrain.frag"
    "${MAP_ROOT}/qml/shaders/water.vert"
    "${MAP_ROOT}/qml/shaders/water.frag"
    "${MAP_ROOT}/qml/shaders/overlay.vert"
    "${MAP_ROOT}/qml/shaders/overlay.frag"
)

if(EMSCRIPTEN)
    # 保留后台几何构建，限制线程数，地图文件在启动时下载到浏览器虚拟文件系统。
    set_target_properties(aksu PROPERTIES QT_WASM_PTHREAD_POOL_SIZE 4 QT_WASM_INITIAL_MEMORY 134217728)
    target_link_options(aksu PRIVATE
        "-O2" "-g0"
        "SHELL:--preload-file \"${CMAKE_CURRENT_BINARY_DIR}/city-data@/cities\""
        "-sMAXIMUM_MEMORY=2147483648"
    )
    set_property(TARGET aksu APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_BINARY_DIR}/city-data/aksu/features.mvt.sqlite"
        "${CMAKE_CURRENT_BINARY_DIR}/city-data/aksu/features.mvtpack"
        "${CMAKE_CURRENT_BINARY_DIR}/city-data/nanjing/features.mvt.sqlite"
        "${CMAKE_CURRENT_BINARY_DIR}/city-data/nanjing/features.mvtpack"
    )
endif()

foreach(asset index.html boot.js style.css coi-serviceworker.js)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/${asset}" "${CMAKE_CURRENT_BINARY_DIR}/${asset}" COPYONLY)
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/.nojekyll" "")
