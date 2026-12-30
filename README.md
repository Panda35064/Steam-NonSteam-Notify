# SteamNonSteam480 (`wsock32.dll` 伴生代理)

在不修改 Steam 本体与 `OpenSteamTool` / `Fluent-Steam-Lua` 上游源码的前提下，通过单个零外部依赖的 `wsock32.dll` 伴生 DLL，在 `steam.exe` 进程内就地改写非 Steam 快捷方式的 `ClientGamesPlayed*` (`715` / `742` / `5410`) 出站 Protobuf 帧，将其 `game_id` 替换为 `480`（Spacewar），保留原有 `game_extra_info` 游戏名称，让好友列表与上线弹窗正常显示你启动的非 Steam 游戏与假入库游戏。

## 具体使用方法

打开 **PowerShell** 或 **Terminal（终端）** 输入命令即可打开安装与管理菜单：

- Windows Defender 或其他杀软偶有误报拦截代理 DLL，若下载被拦截请添加 Steam 目录白名单或手动从 Release 下载。
- 若命令行方式无法访问，可直接前往 [Releases](https://github.com/Panda35064/SteamNonSteam480/releases/latest) 下载压缩包，解压后双击运行 `一键安装.cmd` 即可使用。

### 官方 GitHub 命令（Windows 10 / 11）

```powershell
irm https://raw.githubusercontent.com/Panda35064/SteamNonSteam480/main/get.ps1 | iex
```

### 国内镜像加速命令（`gh-proxy.com`）

```powershell
irm https://gh-proxy.com/https://raw.githubusercontent.com/Panda35064/SteamNonSteam480/main/get.ps1 | iex
```

> 在线安装器支持 `[1] 安装 / 更新`、`[2] 卸载`、`[3] 查看当前状态与日志`，会自动下载最新版本并校验 `SHA256SUMS.txt`，直连失败时自动回退至 `gh-proxy.com` 镜像。

---

## Release 离线包手动安装 / 卸载

从 [Releases](https://github.com/Panda35064/SteamNonSteam480/releases/latest) 下载 `SteamNonSteam480-*.zip` 并解压后，直接双击：
- **`一键安装.cmd`**：自动检测 Steam 目录（兼容 Steam 运行中自动重命名替换），安装并校验 `wsock32.dll` 的 SHA-256，不会触碰任何 OpenSteamTool 文件。
- **`一键卸载.cmd`**：自动移除 `wsock32.dll`、`.old` 残留、旧版 `psapi.dll` 与 `spacewar_broadcast.log`，可选删除配置文件 `spacewar_broadcast.ini`。

也可直接通过 PowerShell 调用（兼容 Windows PowerShell 5.1 与 PowerShell 7）：

```powershell
# 安装（支持手动指定目录与非交互模式）
.\install.ps1
.\install.ps1 -SteamPath "C:\Program Files (x86)\Steam" -NonInteractive

# 卸载（默认保留 spacewar_broadcast.ini，如需一并删除请加 -RemoveConfig）
.\uninstall.ps1
.\uninstall.ps1 -SteamPath "C:\Program Files (x86)\Steam" -RemoveConfig -NonInteractive
```

---

## 工作原理与兼容性

> **为何使用 `wsock32.dll` 而非 `psapi.dll`**：Windows 的 `KnownDLLs` 注册表项包含 `PSAPI.DLL`，导致 `steam.exe` 永远直接加载 `System32\PSAPI.DLL` 而忽略 Steam 目录下的代理。`steamui.dll` 直接导入 `WSOCK32.dll`（序号 `1141` `AcceptEx` / `1142` `GetAcceptExSockaddrs`），且 `WSOCK32.dll` 不在 `KnownDLLs` 中。

- **Steam 客户端更新**：`wsock32.dll` 不是 Steam 清单管理的文件，也不在 Windows `KnownDLLs` 中，Steam 更新不会覆盖或删除它。
- **OpenSteamTool / Fluent-Steam-Lua 内核更新**：内核安装/更新/启停白名单仅包含 `dwmapi.dll`、`xinput1_4.dll`、`OpenSteamTool.dll`（历史清理与外部内核扫描也不涉及 `wsock32.dll`）。
- **与 OST 假入库广播零冲突（后置链式 Hook）**：检测到 `OpenSteamTool.dll` 时，自动识别其 Microsoft Detours x64 跳板（`rbCode` / `oBBuildAndAsyncSendFrame`）并将本代理挂载在 OST **之后**（调用链：`Steam -> OST -> 本代理 -> 原函数`）：
  - **假入库游戏（FSL 广播开启）**：OST 先将假入库游戏改写为快捷方式 ID + 真实游戏名（并保留本地 `PersonaState` / 云存档 / RichPresence 追踪），随后本代理将其就地改为 `480` + 真实游戏名，好友正常收到弹窗。
  - **假入库游戏（FSL 广播关闭 / `display = "none"`）**：OST 保持原 `game_id`，本代理原样透传。
  - **非 Steam 快捷方式**：OST 直接忽略（也不会串入旧的 `g_launchedAppId`），本代理将其就地改为 `480` + 原快捷方式名称。
- **`steamclient64.dll` 版本变化**：运行时自动计算 SHA-256，优先复用 `<Steam>\opensteamtool\pattern\steamclient\{sha256}.toml`；若缺失则自动从 `huanyuejue/steam-monitor` 拉取并缓存，最后回退到特征码扫描；同时主动探测 `diversion64.dll` 与 `steamclient64.dll`。
- 75 个导出函数按原序号完整对齐 `System32\wsock32.dll`（71 个 PE Forwarder 转发至 `ws2_32.*` / `MSWSOCK.*`，4 个函数 `getsockopt`/`recv`/`recvfrom`/`setsockopt` 运行时代理转发至 `System32\wsock32.dll`），仅在 `steam.exe` 进程中启动 Hook 线程。

## 常见问题

### 为什么本机 Steam 不会显示 Spacewar 正在运行？
这是**正常且预期**的行为：本方案不会真的启动 Spacewar 进程，也不影响本地库内状态，而是只在 `steam.exe` 发出 `ClientGamesPlayed*` 报文时，把非 Steam 快捷方式的 `game_id` 就地改为 `480` 并保留原 `game_extra_info`（例如 `"Minecraft"`），使 Steam 服务器将其作为 AppID `480` 的游戏状态广播给好友并触发弹窗。

### 可选热重载配置（`<Steam>\spacewar_broadcast.ini`）
无需重启 Steam，每 2 秒最多检查一次文件修改时间：

```ini
enabled=1
target_appid=480
```

### 日志排查
启动 Steam 后检查 `<Steam>\spacewar_broadcast.log`（每次 `steam.exe` 启动时清空重写）。正常挂载时会看到：
- `Chaining after OST Detours hook: func=... -> rbCode=... (ostDetour=...)`
- `Hooked BBuildAndAsyncSendFrame [..., chain=after-ost]`

## 本地构建

需要 MinGW-w64 (`g++.exe`、`gcc.exe`、`objdump.exe`，自动识别 `MINGW_BIN`、`PATH`、WinGet WinLibs 与 MSYS2)：

```powershell
.\build.ps1
```

## 开源协议

- 本项目源码采用 [MIT License](LICENSE)。
- `third_party/minhook/` 内嵌的 [MinHook](https://github.com/TsudaKageyu/minhook) 保留其原 BSD 2-Clause 协议（见 `third_party/minhook/LICENSE.txt`）。
