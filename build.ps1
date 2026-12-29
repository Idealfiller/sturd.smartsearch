param(
    [switch]$Install,
    [switch]$RunTests
)

$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

if (-not (Test-Path 'sdk\winshun.h') -and -not (Test-Path 'winshun.h')) {
    Write-Error "未找到 winshun.h。请先在 Win顺「设置 › 插件 › 开发者 › 新建插件…」选择 C++ 模板，或从 WinShun 仓库 src/plugins-sdk/ 复制 winshun.h 到本目录或 sdk\winshun.h。"
}

cmake -B build -A x64
cmake --build build --config Release

if ($RunTests) {
    ctest --test-dir build -C Release --output-on-failure
}

if (Test-Path 'quicksearch.exe') {
    Write-Host "编译成功: $PSScriptRoot\quicksearch.exe" -ForegroundColor Green
}

if ($Install) {
    ws plugin install $PSScriptRoot
    Write-Host "已安装到 Win顺，首次启用请运行: ws plugin enable sturd.smartsearch" -ForegroundColor Cyan
}
