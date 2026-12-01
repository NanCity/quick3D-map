param(
    [Parameter(Mandatory = $true)][string]$QtWasmPath,
    [Parameter(Mandatory = $true)][string]$QtHostPath,
    [Parameter(Mandatory = $true)][string]$EmsdkPath
)
$ErrorActionPreference = 'Stop'
$mapRoot = (Resolve-Path "$PSScriptRoot/..").Path
$env:EMSDK = (Resolve-Path $EmsdkPath).Path
$env:EM_CONFIG = "$env:EMSDK/.emscripten"
$env:PATH = "$env:EMSDK/upstream/emscripten;$env:PATH"

cmake -S "$mapRoot/web" -B "$mapRoot/build-web" -G Ninja `
    -DCMAKE_BUILD_TYPE=Release `
    "-DCMAKE_TOOLCHAIN_FILE=$QtWasmPath/lib/cmake/Qt6/qt.toolchain.cmake" `
    "-DQT_HOST_PATH=$QtHostPath" `
    "-DCMAKE_MAKE_PROGRAM=$((Get-Command ninja).Source)"
if ($LASTEXITCODE -ne 0)
{
    throw 'WASM 配置失败'
}
cmake --build "$mapRoot/build-web" --parallel 4
if ($LASTEXITCODE -ne 0)
{
    throw 'WASM 编译失败'
}
python "$mapRoot/tools/package_web_demo.py" --build "$mapRoot/build-web" --output "$mapRoot/build-pages"
if ($LASTEXITCODE -ne 0)
{
    throw '网页打包失败'
}
