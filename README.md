# TitleScope SMTC Proxy（Windows Apple Music 原地区标题代理）

将 Android 版 AM++ 插件 [title-scope-plugin](https://github.com/Tsukizheng/title-scope-plugin) 的**原地区歌曲名/艺人名修正策略**移植到 Windows，作为独立零注入的 SMTC 代理程序运行，专为 **Lyricify**、AMLL 等读取 Windows SMTC 的歌词软件设计。

## 核心功能

1. **监听与转发 Apple Music SMTC**：自动监听 Windows 版 Apple Music（`AppleMusic.exe` / `AppleInc.AppleMusicWin`）会话，自动拆分其常见的 `艺人 — 专辑` 合并字段。
2. **与 Android 版一致的原地区修正引擎**：
   * 自定义语言白名单：日语 (`ja-JP`)、欧美英文原名 (`en-US`)、韩语 (`ko-KR`)、中文/华语 (`zh-Hans-CN`)、其他非拉丁语系。
   * 支持**仅修正罗马音/拉丁标题**、**还原日语中文译名**（如「停表错觉」「那个夏天」）、**欧美英文原名还原**（如「布兰妮·斯皮尔斯」「加州旅馆」）、**拦截日区纯拉丁英文回退**及**艺人原地区语言保护**。
   * 结合 **iTunes Search/Lookup API** 与 **Apple Music 公开网页目录 API**（自动获取匿名 Token 查询 ISRC 与流派，支持 `filter[isrc]` 跨区回退），并持久化缓存至 `%LocalAppData%\TitleScopeSmtcProxy\cache.json`。
3. **适配 Lyricify 歌词滚动**：通过独立的虚拟 SMTC 会话（`TitleScopeSmtcProxy`）实时广播修正后的歌名、艺人、专辑、封面、播放状态与精确时间轴进度（`TimelineProperties`），并将播放/暂停/切歌/拖动进度指令转发回 Apple Music。

## 配合 Lyricify 使用

1. 从本仓库 **Actions → Build Windows SMTC Proxy** 下载最新构建的 `TitleScopeSmtcProxy.exe`（或本地编译）。
2. 启动 Apple Music 桌面端并运行 `TitleScopeSmtcProxy.exe`（支持最小化到系统托盘及开机自启动）。
3. 在 **Lyricify** 的播放源 / SMTC 设置中，选择监听 **`TitleScopeSmtcProxy`** 会话即可。

## 本地编译与打包（Windows）

需要 [.NET 8 SDK](https://dotnet.microsoft.com/download/dotnet/8.0)：

```powershell
# 运行核心策略单元测试
dotnet test tests\TitleScope.Core.Tests\TitleScope.Core.Tests.csproj -c Release

# 打包单文件可执行程序（无需目标机器预装 .NET 运行时）
dotnet publish src\TitleScope.SmtcProxy\TitleScope.SmtcProxy.csproj `
  -c Release -r win-x64 --self-contained true `
  -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true `
  -o publish\win-x64
```

生成文件位于 `publish\win-x64\TitleScopeSmtcProxy.exe`。
