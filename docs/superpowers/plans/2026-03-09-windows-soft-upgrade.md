# Windows Soft Upgrade Implementation Plan

> **For agentic workers:** implement task-by-task. Steps use checkbox syntax.

**Goal:** Windows 安装版走应用内下载 + 哈希校验 + `update.exe` + NSIS `/UPDATE`；免安装版仅引导下载 portable zip；GitLab 预生成并签名 `Uninstall.exe`。

**Architecture:** 主进程负责判定形态、下载、SHA256/MD5 校验、拷贝并拉起 `update.exe` 后退出。`update.exe` 仅负责 `ShellExecuteEx` 安装包、解释退出码、成功后启动新 Orca。NSIS 增加 `/UPDATE` 跳过向导页；正常手装 Finish 页补「运行」勾选。

**Tech Stack:** C++17 / wxWidgets / OpenSSL EVP / Win32 API / NSIS MUI2 / CMake

## Global Constraints

- 形态判定：仅看当前 exe 目录是否存在 `Uninstall.exe`
- 哈希校验只在主进程，不在 `update.exe`
- `/UPDATE` 失败只报错并保留包，不自动开完整向导
- 1223（取消 UAC）用系统 MessageBox，不用 wx
- GitLab 卸载器预生成+签名；GitHub CPack 不承诺签名
- 更新目录：`%LOCALAPPDATA%\snapmaker_Orca\updates`

---

## Task 1: 基础工具（判定 / 目录 / 哈希）

**Files:**
- Create: `src/slic3r/Utils/WindowsSoftUpdate.hpp`
- Create: `src/slic3r/Utils/WindowsSoftUpdate.cpp`
- Modify: `src/libslic3r/Utils.hpp` / `utils.cpp`（若需补 SHA256；已有 `bbl_calc_md5`）
- Modify: `src/slic3r/CMakeLists.txt`（若独立源文件需入库）

- [ ] 实现 `is_windows_installed_build()`：exe 旁有 `Uninstall.exe`
- [ ] 实现 `windows_updates_dir()` → `%LOCALAPPDATA%\snapmaker_Orca\updates`
- [ ] 实现文件 SHA256（OpenSSL），复用 MD5
- [ ] 单元级可手动验证路径拼接与大小写

## Task 2: `update.exe` 助手进程

**Files:**
- Create: `src/windows/SoftUpdateMain.cpp`
- Modify: `src/CMakeLists.txt`（`add_executable(update WIN32 ...)`，安装到与主程序同目录）
- Modify: 打包脚本确保 `update.exe` 进安装目录（gitlab / cpack install）

- [ ] 参数：安装包完整路径；可选安装目录
- [ ] `ShellExecuteEx` 以 `runas` 启动 `"installer.exe" /UPDATE`
- [ ] 等待进程；处理 1223 / 7 / 8 / 9 / 0 / 其他（MessageBox + 日志文件到 updates 目录）
- [ ] 返回 0：启动 `$INSTDIR\snapmaker-orca.exe`（从注册表 InstallLocation 或参数）
- [ ] 失败：提示用户手动运行 updates 目录中的安装包

## Task 3: 主进程下载 + 校验 + 交接

**Files:**
- Modify: `src/slic3r/GUI/GUI_App.hpp`（`VersionInfo` 增加 `file_md5`/`file_sha256`/`file_size`）
- Modify: `src/slic3r/GUI/GUI_App.cpp`（`check_new_version_sf` / config API 填哈希）
- Modify: `src/slic3r/GUI/ReleaseNote.cpp` / `.hpp`（Download 按钮分支）
- Modify: `src/slic3r/GUI/GUI_App.cpp`（强制升级同样分支）

- [ ] 解析并保存 `file_md5` / `file_sha256` / `file_url`
- [ ] 免安装：`wxLaunchDefaultBrowser(url)`（portable zip）
- [ ] 安装版：Http 下载到 updates 目录 → 校验（优先 sha256，否则 md5）→ 拷贝 `update.exe` → `ShellExecute` update → 退出主程序
- [ ] 校验失败：提示，不退出、不拉起 update

## Task 4: NSIS `/UPDATE` + Finish 运行勾选

**Files:**
- Modify: `gitlab_installer.nsi`
- Modify: `installer.nsi`（测试脚本对齐）
- Modify: `cmake/nsis/*`（若 CPack 线也需要 `/UPDATE` 最小支持）

- [ ] `.onInit` 解析 `/UPDATE`，设 `$SoftUpdate`
- [ ] Welcome / License / Directory / StartMenu 的 pre 回调在 soft update 时 `Abort` 跳过
- [ ] 保留 `INSTFILES` 进度页
- [ ] Soft update：Finish 页跳过或自动关闭，不勾选运行（由 update.exe 启动，避免双开）
- [ ] 正常安装：`MUI_FINISHPAGE_RUN` 勾选运行 `snapmaker-orca.exe`

## Task 5: 预生成 Uninstall.exe（对齐评估文档）

**Files:**
- Modify: `gitlab_installer.nsi`（去掉安装时 `WriteUninstaller`，改为 `File` 预生成文件）
- Modify: GitLab 打包脚本（若在本仓或 `snapmaker_test`：先 makensis 产出 Uninstall → signtool → 再打安装包）
- Modify: GitHub CPack：可选 `!uninstfinalize` 预生成**未签名**卸载器，或不改（不承诺签名）
- Reference: `snapmaker_test/docs/windows-uninstaller-signing-assessment.html`

- [ ] GitLab：预生成 + 签名 + 打入包
- [ ] 安装脚本不再 `WriteUninstaller`
- [ ] GitHub：不签；文档/注释标明

## Task 6: 接线验证

- [ ] 安装版目录有 `Uninstall.exe` 时走下载路径（可用本地假 URL/文件测交接）
- [ ] 无 `Uninstall.exe` 时仍开浏览器
- [ ] `/UPDATE` 跳过向导页，失败退出码与 update 弹窗对应
- [ ] 正常手装 Finish 有运行勾选；soft update 成功仅 update 拉起一次

## Out of scope（用户后续）

- 服务器上架新的 installer / portable 包与 JSON 字段填全
- 产品文案最终定稿（下载进度 UI 细节）
