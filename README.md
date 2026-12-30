# TitleScope for Windows Apple Music（客户端内 UI + SMTC 原地区标题增强）

将适用于 Android 端 Apple Music 的增强模块 [AM++](https://github.com/Zennmn/AM-plus-plus) 及[原地区标题增强插件](https://github.com/Tsukizheng/title-scope-plugin)的**原地区歌曲名 / 艺人名 / 专辑名修正策略**移植到 Windows 版 Apple Music。

通过 **Windhawk Mod（v2.0.6）**，现在不仅能修正 SMTC 输出（供 [Lyricify Fusion](https://github.com/WXRIW/Lyricify-App) / [LyricsBlossom](https://github.com/Eplorr/LyricsBlossom) / [BetterLyrics](https://github.com/jayfunc/BetterLyrics) 等歌词软件读取），还可以**直接在 Windows Apple Music 客户端内部原地修正界面显示**（播放栏、迷你播放器、歌单、专辑页、艺人页、搜索结果与推荐卡片）。

---

## 核心解析能力

* **自定义语言白名单**：日语 (`ja-JP`)、欧美英文原名 (`en-US`)、韩语 (`ko-KR`)、中文/华语 (`zh-Hans-CN`)、其他非拉丁语系。
* **智能原地区还原策略**：
  * 仅修正罗马音、还原日语中文译名（含歌名已有假名但艺人为中文译名，如 `イエスタデイ - Official胡子男dism` → `Official髭男dism`）。
  * 支持中文译名还原为原始拉丁/英文艺名（如 `宝儿` → `BoA`、`彩虹乐队` → `L'Arc-en-Ciel`、`凡人谱` → `flumpool`）。
  * 支持欧美英文原名还原、国区 `动画`/`動畫` 流派识别、短歌名防误匹配与 CJK → `en-US` 误判防护。
* **精准目录解析与限流保护**：
  * 优先直接读取 Apple Music 客户端 `IContentDescriptor::get_AdamId()` / `get_CanonicalId()` 直查 Apple Music 网页目录 API（自动提取匿名 ES256 Token），无需文本搜索、几乎不触发限流。
  * 支持 `filter[isrc]` 多版本消歧（时长容差）、`us` 全球区 `?l={targetLanguage}` 兜底、冲突地区证据检测、iTunes API 自动降级。
  * 内置搜索节流与 HTTP 429/403 退避保护，并将非限流负缓存持久化到本地，避免重启后反复重搜已确认无需改写的曲目。

---

## 方案 A：Windhawk Mod 客户端内 UI + SMTC 一体版（推荐）

文件位置：[`windhawk-mod/apple-music-title-scope.wh.cpp`](windhawk-mod/apple-music-title-scope.wh.cpp)（当前版本 `v2.0.6`）

### 工作原理
* **客户端内 UI 原地修正（v2.0 新增）**：
  * 启动时主动通过 `AMP.Utils.dll!GetAppProperty("MainWindow")` 挂载主窗口 `DataContext` 监听，无需等待播放歌曲即可生效。
  * Hook `NowPlayingItem`、`TrackLockup`、`PlaylistTrackLockup`、`AlbumTrackLockup`、`AlbumDetailHeaderLockup`、`SquareLockup`、`PosterLockup`、`ArtistDetailHeader`、`CircleLockup` 及 `Link` 等 WinRT 模型的文本 Getter。
  * 异步解析完成后，通过 `INotifyPropertyChanged` 与 `IObservableVector<Link>::VectorChanged(Reset)` 在 UI 线程**无闪烁原地刷新**曲目、专辑与艺人列。
  * 针对合作曲目（多 `Link` 拼接），拆分建立单艺人别名映射，避免艺人名重复拼接，并过滤年份/发行类型等非艺人副标题。
* **SMTC 原地改写**：
  * 在 `AppleMusic.exe` 进程内 Hook WinRT `ISystemMediaTransportControlsDisplayUpdater::Update`，保留原生 `SourceAppUserModelId`、封面与时间戳，Lyricify / LyricsBlossom / BetterLyrics 等歌词软件无感生效。

### 安装步骤
1. 下载并安装 [Windhawk](https://windhawk.net/)。
2. 打开 Windhawk，点击右下角 **Create a new mod**。
3. 打开 [`windhawk-mod/apple-music-title-scope.wh.cpp`](windhawk-mod/apple-music-title-scope.wh.cpp)，复制全部代码粘贴进编辑器，点击 **Compile mod**。
4. 重启 Apple Music 桌面端即可生效。
   * 在 Windhawk 的 **Details → Settings** 中可随时调整开关与语言白名单（含 `enableInAppUiRewrite`、`romajiOnly`、`restoreJapaneseHanTitles`、`accountStorefront`、`clearCacheOnReload` 等）。
   * 调试日志可通过 `DbgViewMini` / DebugView 或 Windhawk 的 **Advanced → Mod logs** 查看。

### 本地缓存与自动清理
缓存文件位于 `%LOCALAPPDATA%\TitleScopeSmtcHook\`：
* `cache.tsv`：已解析的曲目/专辑原地区元数据缓存。
* `artists.tsv`：艺人地区语言上下文缓存。
* `artist_aliases.tsv`：单艺人别名映射表（用于艺人列、艺人页与合作曲目）。
* `negative.tsv`：非限流未命中/过滤结果的 7 天持久化负缓存（修改设置或开启 `clearCacheOnReload` 时会自动清空）。

> 提示：Mod 启动时会自动清理历史残留的异常缓存条目（如误匹配、年份污染或异常 ID 映射），通常无需手动删除缓存文件。

---

## 方案 B：独立零注入 SMTC 代理程序（`TitleScopeSmtcProxy.exe`）

位于 `src/TitleScope.Core` 与 `src/TitleScope.SmtcProxy`（C# / .NET 8 WinForms 托盘程序），适合不希望安装 Windhawk 的场景。程序会监听 Apple Music SMTC 会话并发布一个独立的 `TitleScopeSmtcProxy` 虚拟 SMTC 会话（仅修正 SMTC，不修改客户端内 UI）。

* 从 [Releases](https://github.com/Tsukizheng/title-scope-smtc-proxy/releases) 下载 `TitleScopeSmtcProxy.exe`，或在 Windows 上从源码构建：

```powershell
dotnet test tests\TitleScope.Core.Tests\TitleScope.Core.Tests.csproj -c Release
dotnet publish src\TitleScope.SmtcProxy\TitleScope.SmtcProxy.csproj `
  -c Release -r win-x64 --self-contained true `
  -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true `
  -o publish\win-x64
```

* 打开应用后，在 SMTC 监听软件中选择监听 `TitleScopeSmtcProxy.exe`。

---

## 辅助工具

* [`tools/Inspect-AppleMusicWinMD.ps1`](tools/Inspect-AppleMusicWinMD.ps1)：用于检查本机已安装的 Windows 版 Apple Music `.winmd` 元数据（接口 IID 与 vtable 槽位），方便后续 Apple Music 大版本更新时重新核对 ABI。

## 已知限制

* **自建资料库歌单**中部分云端曲目不暴露纯数字目录 `AdamId`，只能回退到目录文本搜索；首次滚动超大歌单时可能触发 Apple 搜索接口短暂限流（HTTP 429/403），Mod 会自动退避且不会将限流写入长负缓存，稍后重新浏览或进入专辑页即可自动补齐。
* 适用版本：已基于 Windows 版 Apple Music `1.1795.14598.0`（WinUI 3 / x64）与 Windhawk `1.7.3` 实测通过。
