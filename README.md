# TitleScope for Windows Apple Music（SMTC 原地区标题增强）

将适用于 Android 端 Apple Music 的增强模块 [AM++](https://github.com/Zennmn/AM-plus-plus) 及[原地区标题增强插件](https://github.com/Tsukizheng/title-scope-plugin)的**原地区歌曲名/艺人名修正策略**移植到 Windows 版 Apple Music 的 SMTC 输出,从而使 [Lyricify Fusion](https://github.com/WXRIW/Lyricify-App) / [LyricsBlossom](https://github.com/Eplorr/LyricsBlossom) / [BetterLyrics](https://github.com/jayfunc/BetterLyrics) 等基于 SMTC 监听的歌词软件获得正确的歌名和艺人名。

### 核心解析能力
* 自定义语言白名单：日语 (`ja-JP`)、欧美英文原名 (`en-US`)、韩语 (`ko-KR`)、中文/华语 (`zh-Hans-CN`)、其他非拉丁语系。
* 支持仅修正罗马音、还原日语中文译名（含歌名已有假名但艺人为中文译名，如 `イエスタデイ - Official胡子男dism` → `Official髭男dism`）、欧美英文原名还原、国区 `动画`/`動畫` 流派识别。
* 优先调用 Apple Music 网页目录 API 获取 `ISRC` 与完整流派（自动提取匿名 ES256 Token），支持 `filter[isrc]` 多版本消歧（15s 时长容差）、`us` 全球区 `?l={targetLanguage}` 兜底、冲突地区证据检测与 5s/24h 分级负面缓存，并自动降级至 iTunes API。

本仓库提供两种使用方案：

---

## 方案 A：Windhawk Mod 原地改写 SMTC（推荐）

文件位置：[`windhawk-mod/apple-music-title-scope.wh.cpp`](windhawk-mod/apple-music-title-scope.wh.cpp)

* **工作原理**：在 `AppleMusic.exe` 进程内 Hook WinRT `ISystemMediaTransportControlsDisplayUpdater::Update`，原地改写 Apple Music 自己发出的歌名、艺人名与专辑名；同时只读观察 `UpdateTimelineProperties` 获取曲目时长，**不修改原生封面与时间戳**。
* **核心特性**：
  * **保留 Apple Music 原生 `SourceAppUserModelId`**，Lyricify / LyricsBlossom 等软件针对桌面端 Apple Music 的时间戳补偿与专属优化全部自动生效。
  * **封面零延迟、无残留**，不产生重复 SMTC 卡片。
  * 内置 Windhawk 图形设置页（语言白名单、仅罗马音、还原日语中文译名、账号地区、清缓存、诊断日志）。

### 安装步骤
1. 下载并安装 [Windhawk](https://windhawk.net/)。
2. 打开 Windhawk，点击右下角 **Create a new mod**。
3. 打开 [`windhawk-mod/apple-music-title-scope.wh.cpp`](windhawk-mod/apple-music-title-scope.wh.cpp)，复制全部代码粘贴进编辑器，点击 **Compile mod**。
4. 重启 Apple Music 桌面端即可生效（在 Windhawk 的 **Details → Settings** 中可随时调整语言白名单，在 **Advanced → Mod logs** 中可查看实时解析日志）。

---

## 方案 B：独立零注入 SMTC 代理程序（`TitleScopeSmtcProxy.exe`）

位于 `src/TitleScope.Core` 与 `src/TitleScope.SmtcProxy`（C# / .NET 8 WinForms 托盘程序），适合不希望安装 Windhawk 的场景,会监听 Apple Music SMTC 会话并发布一个独立的 `TitleScopeSmtcProxy` 虚拟 SMTC 会话。
* 从 [Releases](https://github.com/Tsukizheng/title-scope-smtc-proxy/releases) 下载 `TitleScopeSmtcProxy.exe`，或在 Windows 上执行从源码构建：

```powershell
dotnet test tests\TitleScope.Core.Tests\TitleScope.Core.Tests.csproj -c Release
dotnet publish src\TitleScope.SmtcProxy\TitleScope.SmtcProxy.csproj `
  -c Release -r win-x64 --self-contained true `
  -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true `
  -o publish\win-x64
```
* 打开应用后,在 SMTC 监听软件中选择监听 `TitleScopeSmtcProxy.exe`。
