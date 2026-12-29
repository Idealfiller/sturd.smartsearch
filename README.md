# Win顺快搜插件 — 原生 C++ 轻量版（`sturd.smartsearch` v2.0.0）

纯 C++17 + `winshun.h` + 原生 Win32 API 实现，静态链接 CRT（`/MT`），界面全部复用 Win顺 宿主 `hostUi`（零 Qt/Electron/Python 依赖），常驻内存约 **1.5–3 MB**。

## 方式一：GitHub Actions 云端免费编译（推荐，本机无需安装编译器）

1. 在 GitHub 新建一个仓库（公开或私有均可），将本压缩包内全部文件（包含隐藏目录 `.github/workflows/build.yml`）推送到 `main` 分支。
2. 打开仓库的 **Actions** 页面，等待 **Build WinShun Plugin (.wsplugin)** 运行完成（也可点击右侧 **Run workflow** 手动触发）。
3. 工作流会自动在 `windows-latest` 环境中：
   - 从 `LingCore/WinShun` 拉取官方最新 `winshun.h`；
   - 使用 MSVC x64 Release 静态编译 `quicksearch.exe` 并运行单元测试；
   - 打包生成 `sturd.smartsearch-2.0.0.wsplugin` 与 `.sha256` 校验文件。
4. 在 Actions 运行页底部的 **Artifacts** 下载 `sturd.smartsearch-wsplugin`，解压出 `.wsplugin` 后，在 Win顺 **设置 › 插件 › 已安装 › 从压缩包安装**（或执行 `ws plugin install sturd.smartsearch-2.0.0.wsplugin`）即可安装启用。
5. 若推送标签 `git tag v2.0.0 && git push origin v2.0.0`，还会自动创建 GitHub Release 并附带 `.wsplugin` 安装包，方便直接向 `WinShun-plugins` 插件库投稿。

## 方式二：本机编译（Visual Studio / MinGW）

将官方 `winshun.h` 放到项目根目录或 `sdk/winshun.h` 后：

- **VS Developer PowerShell**：
  ```powershell
  .\build.ps1 -RunTests -Install
  ```
- **MinGW g++（免 CMake）**：
  ```powershell
  g++ -std=c++17 -O2 -static -I. -Isdk -Isrc src/main.cpp src/url_utils.cpp src/engines.cpp src/mouse_hook.cpp -o quicksearch.exe -luser32 -lkernel32
  ws plugin install .
  ws plugin enable sturd.smartsearch
  ```

## 权限与数据说明

- **最小权限**：仅声明 `ui`、`selection:read`、`winshun:open`，不申请 `elevated`、`network`、`processes` 或 `files:write`。
- **数据位置**：`%LOCALAPPDATA%\WinShun\plugins\sturd.smartsearch.data\engines.json`（使用 Win32 宽字符 `CreateFileW` + `MoveFileExW` 原子写入，完全兼容中文路径）。
- **许可证**：MIT License
