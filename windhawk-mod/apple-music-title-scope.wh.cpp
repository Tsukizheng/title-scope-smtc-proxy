// ==WindhawkMod==
// @id              apple-music-title-scope
// @name            Apple Music 原地区标题增强 (UI + SMTC)
// @description     原地修正 Windows 版 Apple Music 客户端内部界面（播放栏、迷你播放器、歌单、专辑页、推荐卡片与资料库）及 SMTC 的歌曲名、艺人名与专辑名
// @version         2.0.6
// @author          Tsukizheng
// @github          https://github.com/Tsukizheng/title-scope-smtc-proxy
// @include         AppleMusic.exe
// @architecture    x86-64
// @compilerOptions -lwinhttp -lole32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Apple Music 原地区标题增强 (客户端内 UI + SMTC 一体版)

本 Mod 将 Android 版 AM++ (https://github.com/Zennmn/AM-plus-plus) 与 TitleScope 插件的核心原地区修正策略移植到 Windows 版 Apple Music，同时覆盖：

## 1. 客户端内部界面原地修正（v2.0 新增）
- **顶部播放栏与迷你播放器**：Hook `AMP.Services.CommonModels.NowPlayingItem`（并直接读取精准 `AdamId` 直查 Apple Music 目录 API），异步解析完成后通过 `INotifyPropertyChanged` **无闪烁原地刷新**。
- **歌单、专辑页、推荐区块与资料库**：自动捕获 `TrackLockup`、`AlbumTrackLockup`、`AlbumDetailHeaderLockup`、`SquareLockup`、`PosterLockup`、`ArtistDetailHeader` 与 `Link`（艺人/专辑列），共享本地持久化缓存并支持异步原地刷新。

## 2. SMTC 原地改写
- 直接在 `AppleMusic.exe` 进程内 Hook WinRT `ISystemMediaTransportControlsDisplayUpdater::Update`，保留原生 `SourceAppUserModelId`、封面与时间轴，Lyricify / LyricsBlossom / BetterLyrics 等歌词软件无感生效。
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- enableInAppUiRewrite: true
  $name: 开启客户端内 UI 原地区标题修正
  $description: 修正 Apple Music 顶部播放栏、迷你播放器、歌单、专辑页、推荐卡片与资料库列表中的歌名、艺人名与专辑名
- allowJapanese: true
  $name: 允许日语原名 (ja-JP)
  $description: 将日语歌曲的罗马音或中文译名还原为日文原名
- allowEnglish: true
  $name: 允许欧美英文原名 (en-US)
  $description: 将中文区翻译过的欧美艺人、曲目与专辑名还原为英文原名
- allowKorean: false
  $name: 允许韩语原名 (ko-KR)
- allowChinese: false
  $name: 允许中文 / 华语原名 (zh-Hans-CN)
- allowOtherNonLatin: false
  $name: 允许其他非拉丁语系
- romajiOnly: true
  $name: 仅修正罗马音 / 拉丁标题
  $description: 已有假名、汉字或谚文的标题默认跳过（欧美译名与日语中文译名还原规则除外）
- restoreJapaneseHanTitles: true
  $name: 还原日语中文译名
  $description: 针对被中文区翻译为纯汉字的日语曲目（如「停表错觉」「那个夏天」）自动探测并还原为日文原名
- enableWebCatalogApi: true
  $name: 启用 Apple Music 网页目录 API
  $description: 自动获取匿名 Token 以拿到 ISRC 与完整流派，大幅提升冷门日曲与跨区曲目命中率
- accountStorefront: cn
  $name: 账号地区 (Storefront)
  $description: 你的 Apple Music 账号所在地区代码（例如 cn / hk / tw / us / jp / kr）
- preserveArtistAlbumDash: false
  $name: 保留 SMTC「艺人 — 专辑」合并格式
  $description: 关闭时将修正后的艺人名和专辑名分别写入 SMTC Artist 与 AlbumTitle；开启时若原字段含「 — 」则按原格式拼回 Artist
- enableDebugLog: true
  $name: 输出详细诊断日志
  $description: 在 Windhawk Mod Logs 中打印每首曲目的 UI/SMTC 接收与目录解析详情
- clearCacheOnReload: false
  $name: 保存设置时清空本地缓存
  $description: 勾选并保存设置后立即清空磁盘与内存缓存（执行一次后请手动关闭）
*/
// ==/WindhawkModSettings==

#include <windows.h>
#include <winhttp.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

// ============================================================================
// Minimal WinRT COM ABI definitions (exact IIDs & vtable slots)
// ============================================================================

using HSTRING = void*;

struct WinRtApi {
    using RoInitializeFn = HRESULT(WINAPI*)(int initType);
    using RoUninitializeFn = void(WINAPI*)();
    using RoActivateInstanceFn = HRESULT(WINAPI*)(HSTRING activatableClassId, IUnknown** instance);
    using RoGetActivationFactoryFn = HRESULT(WINAPI*)(HSTRING activatableClassId, REFIID iid, void** factory);
    using WindowsCreateStringFn = HRESULT(WINAPI*)(LPCWSTR sourceString, UINT32 length, HSTRING* string);
    using WindowsDeleteStringFn = HRESULT(WINAPI*)(HSTRING string);
    using WindowsGetStringRawBufferFn = PCWSTR(WINAPI*)(HSTRING string, UINT32* length);

    HMODULE combase = nullptr;
    RoInitializeFn RoInitialize = nullptr;
    RoUninitializeFn RoUninitialize = nullptr;
    RoActivateInstanceFn RoActivateInstance = nullptr;
    RoGetActivationFactoryFn RoGetActivationFactory = nullptr;
    WindowsCreateStringFn WindowsCreateString = nullptr;
    WindowsDeleteStringFn WindowsDeleteString = nullptr;
    WindowsGetStringRawBufferFn WindowsGetStringRawBuffer = nullptr;

    bool Load() {
        combase = LoadLibraryW(L"combase.dll");
        if (!combase) {
            return false;
        }
        RoInitialize = reinterpret_cast<RoInitializeFn>(GetProcAddress(combase, "RoInitialize"));
        RoUninitialize = reinterpret_cast<RoUninitializeFn>(GetProcAddress(combase, "RoUninitialize"));
        RoActivateInstance = reinterpret_cast<RoActivateInstanceFn>(GetProcAddress(combase, "RoActivateInstance"));
        RoGetActivationFactory = reinterpret_cast<RoGetActivationFactoryFn>(GetProcAddress(combase, "RoGetActivationFactory"));
        WindowsCreateString = reinterpret_cast<WindowsCreateStringFn>(GetProcAddress(combase, "WindowsCreateString"));
        WindowsDeleteString = reinterpret_cast<WindowsDeleteStringFn>(GetProcAddress(combase, "WindowsDeleteString"));
        WindowsGetStringRawBuffer = reinterpret_cast<WindowsGetStringRawBufferFn>(GetProcAddress(combase, "WindowsGetStringRawBuffer"));
        return RoActivateInstance && RoGetActivationFactory && WindowsCreateString && WindowsDeleteString && WindowsGetStringRawBuffer;
    }
};

WinRtApi g_winrt;

class ScopedHString {
public:
    ScopedHString() = default;
    explicit ScopedHString(const std::wstring& s) {
        if (g_winrt.WindowsCreateString) {
            g_winrt.WindowsCreateString(s.c_str(), static_cast<UINT32>(s.size()), &h_);
        }
    }
    ~ScopedHString() {
        if (h_ && g_winrt.WindowsDeleteString) {
            g_winrt.WindowsDeleteString(h_);
        }
    }
    ScopedHString(const ScopedHString&) = delete;
    ScopedHString& operator=(const ScopedHString&) = delete;
    HSTRING Get() const { return h_; }
    HSTRING* Put() { return &h_; }

    std::wstring ToWString() const {
        if (!h_ || !g_winrt.WindowsGetStringRawBuffer) {
            return {};
        }
        UINT32 len = 0;
        PCWSTR raw = g_winrt.WindowsGetStringRawBuffer(h_, &len);
        return raw ? std::wstring(raw, len) : std::wstring();
    }

private:
    HSTRING h_ = nullptr;
};

// Verified GUIDs from Windows 10.0.19041.0 SDK
static const GUID IID_IMediaPlayer2 =
    {0x3C841218, 0x2123, 0x4FC5, {0x90, 0x82, 0x2F, 0x88, 0x3F, 0x77, 0xBD, 0xF5}};
static const GUID IID_ISystemMediaTransportControls =
    {0x99FA3FF4, 0x1742, 0x42A6, {0x90, 0x2E, 0x08, 0x7D, 0x41, 0xF9, 0x65, 0xEC}};
static const GUID IID_ISystemMediaTransportControls2 =
    {0xEA98D2F6, 0x7F3C, 0x4AF2, {0xA5, 0x86, 0x72, 0x88, 0x98, 0x08, 0xEF, 0xB1}};
static const GUID IID_ISystemMediaTransportControlsDisplayUpdater =
    {0x8ABBC53E, 0xFA55, 0x4ECF, {0xAD, 0x8E, 0xC9, 0x84, 0xE5, 0xDD, 0x15, 0x50}};
static const GUID IID_IMusicDisplayProperties =
    {0x6BBF0C59, 0xD0A0, 0x4D26, {0x92, 0xA0, 0xF9, 0x78, 0xE1, 0xD1, 0x8E, 0x7B}};
static const GUID IID_IMusicDisplayProperties2 =
    {0x00368462, 0x97D3, 0x44B9, {0xB0, 0x0F, 0x00, 0x8A, 0xFC, 0xEF, 0xAF, 0x18}};

struct IInspectableRaw : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetIids(ULONG* iidCount, IID** iids) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* className) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTrustLevel(int* trustLevel) = 0;
};

// Helper to invoke a COM vtable slot cleanly by verified index
template <typename Fn>
Fn GetVtableMethod(void* obj, size_t slot) {
    auto** vtbl = *reinterpret_cast<void***>(obj);
    return reinterpret_cast<Fn>(vtbl[slot]);
}

// ============================================================================
// UTF-8 / UTF-16 & String helpers
// ============================================================================

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::wstring TrimW(const std::wstring& s) {
    size_t start = 0;
    while (start < s.size() && iswspace(s[start])) start++;
    size_t end = s.size();
    while (end > start && iswspace(s[end - 1])) end--;
    return s.substr(start, end - start);
}

std::string TrimUtf8(const std::string& s) {
    return WideToUtf8(TrimW(Utf8ToWide(s)));
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return s;
}

std::wstring ToLowerW(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        c = static_cast<wchar_t>(towlower(c));
    }
    return out;
}

bool ContainsAsciiCI(const std::string& haystack, const char* needle) {
    std::string h = ToLowerAscii(haystack);
    std::string n = ToLowerAscii(needle);
    return h.find(n) != std::string::npos;
}

// ============================================================================
// Settings & ScopeConfig (1:1 port of TitleScope rules)
// ============================================================================

struct ScopeConfig {
    bool enableInAppUiRewrite = true;
    bool allowJapanese = true;
    bool allowEnglish = true;
    bool allowKorean = false;
    bool allowChinese = false;
    bool allowOtherNonLatin = false;
    bool romajiOnly = true;
    bool restoreJapaneseHanTitles = true;
    bool enableWebCatalogApi = true;
    bool preserveArtistAlbumDash = false;
    bool enableDebugLog = true;
    std::string accountStorefront = "cn";

    std::string NormalizedStorefront() const {
        std::string sf = ToLowerAscii(TrimUtf8(accountStorefront));
        return sf.size() == 2 ? sf : "cn";
    }

    static bool IsKanaChar(wchar_t c) {
        return (c >= 0x3040 && c <= 0x30FF) || (c >= 0xFF65 && c <= 0xFF9F);
    }

    static bool IsHanChar(wchar_t c) {
        return (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF);
    }

    static bool IsHangulChar(wchar_t c) {
        return (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0x1100 && c <= 0x11FF) || (c >= 0x3130 && c <= 0x318F);
    }

    static bool IsLatinChar(wchar_t c) {
        return (c >= 0x0041 && c <= 0x005A) || (c >= 0x0061 && c <= 0x007A) ||
               (c >= 0x00C0 && c <= 0x024F) || (c >= 0x1E00 && c <= 0x1EFF);
    }

    static bool ContainsKana(const std::wstring& s) {
        for (wchar_t c : s) if (IsKanaChar(c)) return true;
        return false;
    }

    static bool ContainsHan(const std::wstring& s) {
        for (wchar_t c : s) if (IsHanChar(c)) return true;
        return false;
    }

    static bool ContainsHangul(const std::wstring& s) {
        for (wchar_t c : s) if (IsHangulChar(c)) return true;
        return false;
    }

    static bool ContainsCjkKanaOrHangul(const std::wstring& s) {
        for (wchar_t c : s) if (IsKanaChar(c) || IsHanChar(c) || IsHangulChar(c)) return true;
        return false;
    }

    static bool ContainsLatinLetter(const std::wstring& s) {
        for (wchar_t c : s) if (IsLatinChar(c)) return true;
        return false;
    }

    static bool ContainsNonLatinLetter(const std::wstring& s) {
        for (wchar_t c : s) if (iswalpha(c) && !IsLatinChar(c)) return true;
        return false;
    }

    static bool ContainsForeignNameMiddot(const std::wstring& s) {
        return s.find(L'\u00B7') != std::wstring::npos ||
               s.find(L'\u2022') != std::wstring::npos ||
               s.find(L'\u30FB') != std::wstring::npos;
    }

    static bool IsEnglishLanguage(const std::string& raw) {
        std::string n = ToLowerAscii(TrimUtf8(raw));
        return n == "en" || n.rfind("en-", 0) == 0;
    }

    static bool IsJapaneseLanguage(const std::string& raw) {
        std::string n = ToLowerAscii(TrimUtf8(raw));
        return n == "ja" || n.rfind("ja-", 0) == 0;
    }

    bool IsLanguageAllowed(const std::string& raw) const {
        std::string n = ToLowerAscii(TrimUtf8(raw));
        if (n.empty()) return false;
        if (n == "ja" || n.rfind("ja-", 0) == 0) return allowJapanese;
        if (n == "ko" || n.rfind("ko-", 0) == 0) return allowKorean;
        if (n == "zh" || n.rfind("zh-", 0) == 0) return allowChinese;
        if (n == "en" || n.rfind("en-", 0) == 0) return allowEnglish;
        return allowOtherNonLatin;
    }

    bool ShouldCorrectTitle(const std::wstring& title) const {
        if (!romajiOnly) return true;
        if (TrimW(title).empty()) return false;
        return !ContainsCjkKanaOrHangul(title);
    }

    bool IsAliasAllowed(const std::string& lang, const std::wstring& title, const std::wstring& artist) const {
        if (!TrimUtf8(lang).empty()) {
            return IsLanguageAllowed(lang);
        }
        std::wstring combined = TrimW(title + L" " + artist);
        if (combined.empty()) return false;
        if (ContainsHangul(combined)) return allowKorean;
        if (ContainsKana(combined)) return allowJapanese;
        if (ContainsHan(combined)) return allowJapanese || allowChinese;
        if (ContainsLatinLetter(combined) && !ContainsNonLatinLetter(combined)) return allowEnglish;
        return allowOtherNonLatin;
    }

    static bool IsWesternIsrc(const std::string& isrc) {
        static const std::unordered_set<std::string> kWestern = {
            "US","GB","UK","CA","AU","NZ","IE","QM","QZ","GX","BX",
            "SE","NO","DK","FI","IS","NL","BE","DE","AT","CH","FR",
            "ES","PT","IT","PL","CZ","HU","RO","HR","SK","SI","EE",
            "LV","LT","LU","MT","CY","MX","BR","AR","CL","CO","ZA",
            "JM","BB","TT","PR"
        };
        std::string t = TrimUtf8(isrc);
        if (t.size() < 2) return false;
        std::string cc = t.substr(0, 2);
        for (char& c : cc) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - ('a' - 'A'));
        return kWestern.count(cc) > 0;
    }

    static bool IsJapaneseGenre(const std::wstring& g) {
        std::wstring n = ToLowerW(TrimW(g));
        static const wchar_t* kMarkers[] = {
            L"j-pop", L"j-rock", L"japanese", L"anime", L"アニメ", L"enka", L"kayokyoku", L"歌謡曲",
            L"日本", L"日语", L"日語", L"动漫", L"動漫", L"动画", L"動畫", L"演歌"
        };
        for (auto* m : kMarkers) if (n.find(m) != std::wstring::npos) return true;
        return false;
    }

    static bool IsKoreanGenre(const std::wstring& g) {
        std::wstring n = ToLowerW(TrimW(g));
        static const wchar_t* kMarkers[] = {
            L"k-pop", L"k-rock", L"k-indie", L"k-hip-hop", L"korean",
            L"韩国", L"韓國", L"韩语", L"韓語"
        };
        for (auto* m : kMarkers) if (n.find(m) != std::wstring::npos) return true;
        return false;
    }

    static bool IsChineseGenre(const std::wstring& g) {
        std::wstring n = ToLowerW(TrimW(g));
        static const wchar_t* kMarkers[] = {
            L"mandopop", L"cantopop", L"cantopop/hk-pop", L"c-pop", L"tai-pop", L"chinese",
            L"国语", L"國語", L"华语", L"華語", L"粤语", L"粵語",
            L"中文", L"香港", L"台湾", L"台灣", L"中国", L"中國", L"hong kong", L"taiwan"
        };
        for (auto* m : kMarkers) if (n.find(m) != std::wstring::npos) return true;
        return false;
    }

    static bool IsChineseOrKoreanGenre(const std::wstring& g) {
        return IsKoreanGenre(g) || IsChineseGenre(g);
    }

    static bool IsOtherRegionalGenre(const std::wstring& g) {
        std::wstring n = ToLowerW(TrimW(g));
        static const wchar_t* kMarkers[] = {
            L"britpop", L"french pop", L"german pop", L"latin", L"latin pop", L"brazilian", L"mpb",
            L"indian pop", L"bollywood", L"thai pop", L"russian pop", L"arabic pop"
        };
        for (auto* m : kMarkers) if (n.find(m) != std::wstring::npos) return true;
        return false;
    }

    static bool IsCjkOrAsianGenre(const std::wstring& g) {
        std::wstring n = ToLowerW(TrimW(g));
        static const wchar_t* kMarkers[] = {
            L"j-pop", L"j-rock", L"k-pop", L"k-rock", L"k-indie", L"k-hip-hop",
            L"c-pop", L"mandopop", L"cantopop", L"cantopop/hk-pop", L"tai-pop",
            L"japanese", L"korean", L"chinese", L"hong kong", L"taiwan",
            L"anime", L"アニメ", L"enka", L"kayokyoku", L"歌謡曲", L"thai", L"bollywood", L"indian",
            L"arabic", L"russian",
            L"日本", L"日语", L"日語", L"韩国", L"韓國", L"韩语", L"韓語",
            L"国语", L"國語", L"华语", L"華語", L"粤语", L"粵語", L"中文",
            L"中国", L"中國", L"台湾", L"台灣", L"香港", L"亚洲", L"亞洲",
            L"演歌", L"歌谣", L"歌謠", L"动漫", L"動漫", L"动画", L"動畫"
        };
        for (auto* m : kMarkers) if (n.find(m) != std::wstring::npos) return true;
        return false;
    }

    static bool IsWesternRestorationAlias(
        const std::wstring& aliasTitle, const std::wstring& aliasArtist,
        const std::wstring& locTitle, const std::wstring& locArtist) {
        if (ContainsKana(locTitle) || ContainsHangul(locTitle) ||
            ContainsKana(locArtist) || ContainsHangul(locArtist)) return false;
        bool artistRestored = ContainsHan(locArtist) && !TrimW(aliasArtist).empty() &&
                              !ContainsCjkKanaOrHangul(aliasArtist) && ContainsLatinLetter(aliasArtist);
        bool titleRestored = ContainsHan(locTitle) && !TrimW(aliasTitle).empty() &&
                             !ContainsCjkKanaOrHangul(aliasTitle) && ContainsLatinLetter(aliasTitle);
        return artistRestored || titleRestored;
    }

    static bool IsSuspiciousJapaneseLatinFallback(
        const std::string& lang, const std::wstring& aliasTitle, const std::wstring& rawLocTitle) {
        if (!IsJapaneseLanguage(lang)) return false;
        if (!ContainsHan(rawLocTitle) || ContainsKana(rawLocTitle)) return false;
        if (TrimW(aliasTitle).empty()) return false;
        return ContainsLatinLetter(aliasTitle) && !ContainsCjkKanaOrHangul(aliasTitle);
    }

    static bool IsConflictingEnglishAliasForKnownLanguage(
        const std::string& aliasLang, const std::string& knownNonEnglishLang) {
        if (!IsEnglishLanguage(aliasLang)) return false;
        if (TrimUtf8(knownNonEnglishLang).empty()) return false;
        return !IsEnglishLanguage(knownNonEnglishLang);
    }

    static std::wstring NormalizeAsciiAlphaNum(const std::wstring& s) {
        std::wstring out;
        out.reserve(s.size());
        for (wchar_t c : s) {
            if ((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9')) out.push_back(c);
            else if (c >= L'A' && c <= L'Z') out.push_back(static_cast<wchar_t>(c + (L'a' - L'A')));
        }
        return out;
    }

    static bool IsConfidentJapaneseArtistRestoreAlias(
        const std::wstring& aliasTitle, const std::wstring& aliasArtist,
        const std::wstring& locTitle, const std::wstring& locArtist) {
        if (ContainsHangul(aliasArtist) || ContainsHangul(aliasTitle)) return false;
        bool latinToJp = !ContainsCjkKanaOrHangul(locArtist) && ContainsLatinLetter(locArtist) &&
                         (ContainsKana(aliasArtist) || ContainsHan(aliasArtist));
        bool hanToLatin = ContainsHan(locArtist) && !ContainsKana(locArtist) && !ContainsHangul(locArtist) &&
                          !ContainsCjkKanaOrHangul(aliasArtist) && ContainsLatinLetter(aliasArtist);
        if (!latinToJp && !hanToLatin) return false;
        auto na = NormalizeAsciiAlphaNum(aliasTitle);
        auto nl = NormalizeAsciiAlphaNum(locTitle);
        if (!na.empty() && na == nl) return true;
        return ToLowerW(TrimW(aliasTitle)) == ToLowerW(TrimW(locTitle));
    }

    static std::wstring NormalizeEnglishComparable(const std::wstring& s) {
        std::wstring out;
        for (wchar_t c : s) {
            if (c == L'$') c = L's';
            wchar_t lc = static_cast<wchar_t>(towlower(c));
            if (iswalnum(lc)) out.push_back(lc);
        }
        return out;
    }

    static bool IsConfidentEnglishSongAlias(
        const std::wstring& aliasTitle, const std::wstring& aliasArtist,
        const std::wstring& locTitle, const std::wstring& locArtist) {
        if (ContainsKana(locTitle) || ContainsHangul(locTitle) ||
            ContainsKana(locArtist) || ContainsHangul(locArtist)) return false;
        if (IsWesternRestorationAlias(aliasTitle, aliasArtist, locTitle, locArtist)) return true;
        if (!ContainsCjkKanaOrHangul(locTitle) && !ContainsCjkKanaOrHangul(locArtist) &&
            !TrimW(aliasTitle).empty() && !ContainsCjkKanaOrHangul(aliasTitle) &&
            (TrimW(aliasArtist).empty() || !ContainsCjkKanaOrHangul(aliasArtist))) {
            auto na = NormalizeEnglishComparable(aliasTitle);
            auto nb = NormalizeEnglishComparable(locTitle);
            bool titleOk = !na.empty() && !nb.empty() && (na == nb || na.rfind(nb, 0) == 0 || nb.rfind(na, 0) == 0);
            if (!titleOk) return false;
            auto aa = NormalizeEnglishComparable(aliasArtist);
            auto ab = NormalizeEnglishComparable(locArtist);
            if (aa.empty() || ab.empty()) return true;
            return aa == ab || aa.rfind(ab, 0) == 0 || ab.rfind(aa, 0) == 0 ||
                   (std::min(aa.size(), ab.size()) >= 3 &&
                    (aa.find(ab) != std::wstring::npos || ab.find(aa) != std::wstring::npos));
        }
        return false;
    }

    bool ShouldProbeEnglishCandidate(const std::wstring& title, const std::wstring& artist) const {
        if (!allowEnglish) return false;
        if (ContainsKana(title) || ContainsHangul(title) ||
            ContainsKana(artist) || ContainsHangul(artist)) return false;
        if (!TrimW(artist).empty()) {
            if (ContainsHan(artist) && (ContainsForeignNameMiddot(artist) ||
                artist.find(L"乐队") != std::wstring::npos || artist.find(L"樂隊") != std::wstring::npos)) {
                return true;
            }
            if (ContainsLatinLetter(artist) && !ContainsCjkKanaOrHangul(artist)) return true;
        }
        return false;
    }

    bool ShouldProbeJapaneseHanCandidate(
        const std::wstring& title, const std::wstring& artist, bool isJapaneseContext) const {
        if (!allowJapanese || !restoreJapaneseHanTitles) return false;
        if (ContainsHangul(title) || ContainsHangul(artist)) return false;
        if (!ContainsHan(title) || ContainsKana(title)) return false;
        if (isJapaneseContext || ContainsKana(artist)) return true;
        return true;
    }

    static bool HasConflictingRegionalEvidence(
        const std::vector<std::wstring>& genres, const std::string& isrc) {
        std::unordered_set<std::string> eastAsian;
        for (const auto& g : genres) {
            if (TrimW(g).empty()) continue;
            if (IsOtherRegionalGenre(g)) return true;
            if (IsJapaneseGenre(g)) eastAsian.insert("ja-JP");
            if (IsKoreanGenre(g)) eastAsian.insert("ko-KR");
            if (IsChineseGenre(g)) eastAsian.insert("zh-Hans-CN");
        }
        if (isrc.size() >= 2) {
            std::string cc = isrc.substr(0, 2);
            for (char& c : cc) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - ('a' - 'A'));
            if (cc == "JP") eastAsian.insert("ja-JP");
            else if (cc == "KR") eastAsian.insert("ko-KR");
            else if (cc == "CN" || cc == "HK" || cc == "MO" || cc == "TW") eastAsian.insert("zh-Hans-CN");
        }
        return eastAsian.size() > 1;
    }

    std::string InferOriginalLanguage(
        const std::vector<std::wstring>& genres, const std::string& isrc) const {
        if (HasConflictingRegionalEvidence(genres, isrc)) return "";
        bool anyAsian = false;
        for (const auto& g : genres) {
            if (TrimW(g).empty()) continue;
            if (IsJapaneseGenre(g)) return allowJapanese ? "ja-JP" : "";
            if (IsKoreanGenre(g)) return allowKorean ? "ko-KR" : "";
            if (IsChineseGenre(g)) return allowChinese ? "zh-Hans-CN" : "";
            if (IsCjkOrAsianGenre(g)) anyAsian = true;
        }
        if (isrc.size() >= 2) {
            std::string cc = isrc.substr(0, 2);
            for (char& c : cc) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - ('a' - 'A'));
            if (cc == "JP") return allowJapanese ? "ja-JP" : "";
            if (cc == "KR") return allowKorean ? "ko-KR" : "";
            if (cc == "CN" || cc == "HK" || cc == "MO" || cc == "TW") return allowChinese ? "zh-Hans-CN" : "";
            if (!anyAsian && IsWesternIsrc(isrc)) return allowEnglish ? "en-US" : "";
        }
        return "";
    }

    std::string InferAlbumOriginalLanguage(
        const std::vector<std::wstring>& genres, const std::wstring& title, const std::wstring& artist) const {
        std::string byGenre = InferOriginalLanguage(genres, "");
        if (!byGenre.empty()) return byGenre;
        if (allowJapanese && !ContainsHangul(title) && !ContainsHangul(artist) &&
            (ContainsKana(title) || ContainsKana(artist))) {
            return "ja-JP";
        }
        for (const auto& g : genres) if (IsCjkOrAsianGenre(g)) return "";
        if (!allowEnglish) return "";
        if (ContainsKana(title) || ContainsHangul(title) || ContainsKana(artist) || ContainsHangul(artist)) return "";
        bool chineseWesternArtist = !TrimW(artist).empty() && ContainsHan(artist) &&
                                    (ContainsForeignNameMiddot(artist) ||
                                     artist.find(L"乐队") != std::wstring::npos ||
                                     artist.find(L"樂隊") != std::wstring::npos);
        bool chineseTitleLatinArtist = ContainsHan(title) && !TrimW(artist).empty() &&
                                       ContainsLatinLetter(artist) && !ContainsCjkKanaOrHangul(artist);
        if (chineseWesternArtist || chineseTitleLatinArtist) return "en-US";
        return "";
    }
};

std::mutex g_configMutex;
ScopeConfig g_config;

ScopeConfig GetConfigCopy() {
    std::lock_guard<std::mutex> lock(g_configMutex);
    return g_config;
}

void LogDebug(const std::wstring& msg) {
    if (GetConfigCopy().enableDebugLog) {
        Wh_Log(L"[TitleScope] %s", msg.c_str());
    }
}

// ============================================================================
// Lightweight JSON parser (UTF-8, full \uXXXX + surrogate pair support)
// ============================================================================

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolVal = false;
    double numVal = 0.0;
    std::string strVal;
    std::vector<JsonValue> arrVal;
    std::unordered_map<std::string, JsonValue> objVal;

    const JsonValue* Get(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        auto it = objVal.find(key);
        return it == objVal.end() ? nullptr : &it->second;
    }
    std::string GetString(const std::string& key) const {
        const auto* v = Get(key);
        return (v && v->type == Type::String) ? v->strVal : std::string();
    }
    int64_t GetInt64(const std::string& key, int64_t def = 0) const {
        const auto* v = Get(key);
        return (v && v->type == Type::Number) ? static_cast<int64_t>(v->numVal) : def;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : s_(src) {}

    bool Parse(JsonValue& out) {
        SkipWs();
        if (!ParseValue(out)) return false;
        return true;
    }

private:
    const std::string& s_;
    size_t p_ = 0;

    void SkipWs() {
        while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\t' || s_[p_] == '\r' || s_[p_] == '\n')) p_++;
    }

    static void AppendUtf8CodePoint(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool ParseHex4(uint32_t& val) {
        if (p_ + 4 > s_.size()) return false;
        val = 0;
        for (int i = 0; i < 4; i++) {
            char c = s_[p_++];
            val <<= 4;
            if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    bool ParseString(std::string& out) {
        if (p_ >= s_.size() || s_[p_] != '"') return false;
        p_++;
        out.clear();
        while (p_ < s_.size()) {
            char c = s_[p_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (p_ >= s_.size()) return false;
                char esc = s_[p_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!ParseHex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF && p_ + 6 <= s_.size() && s_[p_] == '\\' && s_[p_ + 1] == 'u') {
                            p_ += 2;
                            uint32_t low = 0;
                            if (!ParseHex4(low)) return false;
                            if (low >= 0xDC00 && low <= 0xDFFF) {
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                            }
                        }
                        AppendUtf8CodePoint(out, cp);
                        break;
                    }
                    default: out.push_back(esc); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool ParseValue(JsonValue& out) {
        SkipWs();
        if (p_ >= s_.size()) return false;
        char c = s_[p_];
        if (c == '"') {
            out.type = JsonValue::Type::String;
            return ParseString(out.strVal);
        }
        if (c == '{') {
            p_++;
            out.type = JsonValue::Type::Object;
            SkipWs();
            if (p_ < s_.size() && s_[p_] == '}') { p_++; return true; }
            while (p_ < s_.size()) {
                SkipWs();
                std::string key;
                if (!ParseString(key)) return false;
                SkipWs();
                if (p_ >= s_.size() || s_[p_] != ':') return false;
                p_++;
                JsonValue val;
                if (!ParseValue(val)) return false;
                out.objVal[std::move(key)] = std::move(val);
                SkipWs();
                if (p_ < s_.size() && s_[p_] == ',') { p_++; continue; }
                if (p_ < s_.size() && s_[p_] == '}') { p_++; return true; }
                return false;
            }
            return false;
        }
        if (c == '[') {
            p_++;
            out.type = JsonValue::Type::Array;
            SkipWs();
            if (p_ < s_.size() && s_[p_] == ']') { p_++; return true; }
            while (p_ < s_.size()) {
                JsonValue elem;
                if (!ParseValue(elem)) return false;
                out.arrVal.push_back(std::move(elem));
                SkipWs();
                if (p_ < s_.size() && s_[p_] == ',') { p_++; continue; }
                if (p_ < s_.size() && s_[p_] == ']') { p_++; return true; }
                return false;
            }
            return false;
        }
        if (s_.compare(p_, 4, "true") == 0) {
            p_ += 4; out.type = JsonValue::Type::Bool; out.boolVal = true; return true;
        }
        if (s_.compare(p_, 5, "false") == 0) {
            p_ += 5; out.type = JsonValue::Type::Bool; out.boolVal = false; return true;
        }
        if (s_.compare(p_, 4, "null") == 0) {
            p_ += 4; out.type = JsonValue::Type::Null; return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            size_t start = p_;
            if (s_[p_] == '-') p_++;
            while (p_ < s_.size() && ((s_[p_] >= '0' && s_[p_] <= '9') || s_[p_] == '.' ||
                   s_[p_] == 'e' || s_[p_] == 'E' || s_[p_] == '+' || s_[p_] == '-')) p_++;
            try {
                out.numVal = std::stod(s_.substr(start, p_ - start));
                out.type = JsonValue::Type::Number;
                return true;
            } catch (...) {
                return false;
            }
        }
        return false;
    }
};

// ============================================================================
// WinHTTP HTTPS Client (automatic Windows system proxy + gzip/deflate)
// ============================================================================

std::string UrlEncodeUtf8(const std::string& s) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

struct HttpResponse {
    DWORD statusCode = 0;
    std::string body;
};

HttpResponse HttpGet(const std::wstring& host, const std::wstring& pathAndQuery, const std::wstring& extraHeaders = L"") {
    HttpResponse res;
    HINTERNET hSession = WinHttpOpen(
        L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!hSession) return res;

    WinHttpSetTimeouts(hSession, 6000, 6000, 6000, 10000);
    DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_ALL;
    WinHttpSetOption(hSession, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (hConnect) {
        HINTERNET hRequest = WinHttpOpenRequest(
            hConnect, L"GET", pathAndQuery.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (hRequest) {
            if (!extraHeaders.empty()) {
                WinHttpAddRequestHeaders(hRequest, extraHeaders.c_str(), static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
            }
            if (WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hRequest, nullptr)) {
                DWORD statusSize = sizeof(res.statusCode);
                WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &res.statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
                DWORD avail = 0;
                while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
                    size_t oldSize = res.body.size();
                    res.body.resize(oldSize + avail);
                    DWORD read = 0;
                    if (!WinHttpReadData(hRequest, res.body.data() + oldSize, avail, &read)) break;
                    res.body.resize(oldSize + read);
                }
            }
            WinHttpCloseHandle(hRequest);
        }
        WinHttpCloseHandle(hConnect);
    }
    WinHttpCloseHandle(hSession);
    return res;
}

// ============================================================================
// Persistent TSV Cache & Artist Language Memory
// ============================================================================

struct ResolvedAlias {
    std::string language;
    std::wstring title;
    std::wstring artist;
    std::wstring album;
    std::string trackId;
    std::string isrc;
};

struct TrackCache {
    std::mutex mtx;
    std::unordered_map<std::wstring, ResolvedAlias> tracks;
    std::unordered_map<std::wstring, std::string> artistLangs;
    std::unordered_map<std::wstring, std::pair<std::wstring, std::string>> artistAliases; // rawLower -> (resolved, lang)
    std::unordered_map<std::wstring, std::pair<std::wstring, std::string>> albumAliases;  // rawLower -> (resolved, lang)
    std::wstring dataDir;

    static std::string EscapeField(const std::string& s) {
        std::string out;
        out.reserve(s.size());
        for (char c : s) {
            if (c == '\t' || c == '\r' || c == '\n') out.push_back(' ');
            else out.push_back(c);
        }
        return out;
    }

    void InitDir() {
        wchar_t buf[MAX_PATH] = {};
        if (GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH) > 0) {
            dataDir = std::wstring(buf) + L"\\TitleScopeSmtcHook";
            CreateDirectoryW(dataDir.c_str(), nullptr);
        }
    }

    static bool IsMetadataSubtitleNotArtist(const std::wstring& s) {
        std::wstring t = TrimW(s);
        if (t.empty()) return true;
        // Middle dot / bullet separators like "Single · 2026年" or "专辑 · 2020"
        if (t.find(L'\x00B7') != std::wstring::npos || t.find(L'\x2022') != std::wstring::npos) {
            return true;
        }
        // Year with "年" suffix, e.g. "2009年", "2026年"
        if (t.size() >= 2 && t.back() == L'\x5E74') {
            bool allDigits = true;
            for (size_t i = 0; i + 1 < t.size(); ++i) {
                if (t[i] < L'0' || t[i] > L'9') {
                    allDigits = false;
                    break;
                }
            }
            if (allDigits) return true;
        }
        // Bare 4-digit year 1900..2099
        if (t.size() == 4) {
            bool allDigits = true;
            for (wchar_t ch : t) {
                if (ch < L'0' || ch > L'9') {
                    allDigits = false;
                    break;
                }
            }
            if (allDigits) {
                int y = (t[0] - L'0') * 1000 + (t[1] - L'0') * 100 + (t[2] - L'0') * 10 + (t[3] - L'0');
                if (y >= 1900 && y <= 2099) return true;
            }
        }
        std::wstring low = ToLowerW(t);
        if (low.find(L" - single") != std::wstring::npos ||
            low.find(L" - ep") != std::wstring::npos ||
            low.find(L" (single)") != std::wstring::npos ||
            low.find(L" (ep)") != std::wstring::npos) {
            return true;
        }
        return false;
    }

    static std::vector<std::wstring> SplitArtistTokens(const std::wstring& s) {
        std::vector<std::wstring> out;
        std::wstring trimmed = TrimW(s);
        if (trimmed.empty()) return out;

        static const wchar_t* kDelims[] = {
            L" & ", L" \x00D7 ", L"\x00D7", L"\x3001", L", ", L" / ",
            L" feat. ", L" ft. ", L" with ", L" vs. "
        };

        std::wstring low = ToLowerW(trimmed);
        size_t start = 0;
        while (start < trimmed.size()) {
            size_t bestPos = std::wstring::npos;
            size_t bestLen = 0;
            for (const wchar_t* d : kDelims) {
                size_t dLen = wcslen(d);
                size_t pos = low.find(d, start);
                if (pos != std::wstring::npos && (bestPos == std::wstring::npos || pos < bestPos)) {
                    bestPos = pos;
                    bestLen = dLen;
                }
            }
            if (bestPos == std::wstring::npos) {
                std::wstring part = TrimW(trimmed.substr(start));
                if (!part.empty()) out.push_back(std::move(part));
                break;
            }
            std::wstring part = TrimW(trimmed.substr(start, bestPos - start));
            if (!part.empty()) out.push_back(std::move(part));
            start = bestPos + bestLen;
        }
        return out;
    }

    static bool LooksLikeMultiArtist(const std::wstring& s) {
        return SplitArtistTokens(s).size() > 1;
    }

    static bool IsValidArtistAliasMapping(const std::wstring& rawArtist, const std::wstring& resolvedArtist) {
        std::wstring raw = TrimW(rawArtist);
        std::wstring res = TrimW(resolvedArtist);
        if (raw.empty() || res.empty() || ToLowerW(raw) == ToLowerW(res)) return false;
        if (IsMetadataSubtitleNotArtist(raw) || IsMetadataSubtitleNotArtist(res)) return false;
        // Never map a single artist token to a multi-artist collaboration string
        if (SplitArtistTokens(raw).size() == 1 && SplitArtistTokens(res).size() > 1) return false;
        return true;
    }

    void Load() {
        std::lock_guard<std::mutex> lock(mtx);
        if (dataDir.empty()) InitDir();
        if (dataDir.empty()) return;

        tracks.clear();
        artistLangs.clear();
        artistAliases.clear();
        albumAliases.clear();
        bool needPersistCleanup = false;

        {
            std::ifstream in(WideToUtf8(dataDir + L"\\cache.tsv"), std::ios::binary);
            std::string line;
            while (std::getline(in, line)) {
                std::vector<std::string> cols;
                std::stringstream ss(line);
                std::string item;
                while (std::getline(ss, item, '\t')) cols.push_back(item);
                if (cols.size() >= 5) {
                    ResolvedAlias a;
                    a.language = cols[1];
                    a.title = Utf8ToWide(cols[2]);
                    a.artist = Utf8ToWide(cols[3]);
                    a.album = Utf8ToWide(cols[4]);
                    if (cols.size() >= 6) a.trackId = cols[5];
                    if (cols.size() >= 7) a.isrc = cols[6];
                    std::wstring key = Utf8ToWide(cols[0]);
                    // Auto-purge stale v2.0.1 entries where an album adamId was erroneously cached under id: with a track's trackId
                    if (key.rfind(L"id:", 0) == 0 && !a.trackId.empty()) {
                        std::wstring idPart = key.substr(3);
                        if (idPart != Utf8ToWide(a.trackId)) {
                            needPersistCleanup = true;
                            continue;
                        }
                    }
                    // Also seed artist/album aliases from existing title|artist|album keys
                    if (key.rfind(L"id:", 0) != 0 && key.rfind(L"album:", 0) != 0) {
                        size_t p1 = key.find(L'|');
                        if (p1 != std::wstring::npos) {
                            size_t p2 = key.find(L'|', p1 + 1);
                            std::wstring rawTit = key.substr(0, p1);
                            std::wstring rawArt = (p2 == std::wstring::npos) ? key.substr(p1 + 1) : key.substr(p1 + 1, p2 - p1 - 1);
                            std::wstring rawAlb = (p2 == std::wstring::npos) ? L"" : key.substr(p2 + 1);
                            // Auto-purge stale false matches where CJK title/artist was mapped to en-US (e.g. Zzz - 佐咲紗花 -> bye mugen)
                            if (a.language.rfind("en", 0) == 0 &&
                                (ScopeConfig::ContainsCjkKanaOrHangul(rawArt) || ScopeConfig::ContainsCjkKanaOrHangul(rawTit))) {
                                needPersistCleanup = true;
                                continue;
                            }
                            if (IsValidArtistAliasMapping(rawArt, a.artist)) {
                                auto rawParts = SplitArtistTokens(rawArt);
                                auto resParts = SplitArtistTokens(a.artist);
                                if (rawParts.size() > 1 && rawParts.size() == resParts.size()) {
                                    for (size_t i = 0; i < rawParts.size(); ++i) {
                                        if (IsValidArtistAliasMapping(rawParts[i], resParts[i])) {
                                            artistAliases[ToLowerW(rawParts[i])] = {resParts[i], a.language};
                                        }
                                    }
                                }
                                artistAliases[rawArt] = {a.artist, a.language};
                            }
                            if (!rawAlb.empty() && !a.album.empty() && ToLowerW(a.album) != rawAlb) {
                                albumAliases[rawAlb] = {a.album, a.language};
                            }
                        }
                    }
                    tracks[std::move(key)] = std::move(a);
                }
            }
        }
        {
            std::ifstream in(WideToUtf8(dataDir + L"\\artists.tsv"), std::ios::binary);
            std::string line;
            while (std::getline(in, line)) {
                auto tab = line.find('\t');
                if (tab != std::string::npos) {
                    artistLangs[Utf8ToWide(line.substr(0, tab))] = line.substr(tab + 1);
                }
            }
        }
        {
            std::ifstream in(WideToUtf8(dataDir + L"\\artist_aliases.tsv"), std::ios::binary);
            std::string line;
            while (std::getline(in, line)) {
                std::vector<std::string> cols;
                std::stringstream ss(line);
                std::string item;
                while (std::getline(ss, item, '\t')) cols.push_back(item);
                if (cols.size() >= 3) {
                    std::wstring k = Utf8ToWide(cols[0]);
                    std::wstring v = Utf8ToWide(cols[1]);
                    if (!IsValidArtistAliasMapping(k, v) ||
                        (cols[2].rfind("en", 0) == 0 && ScopeConfig::ContainsCjkKanaOrHangul(k))) {
                        needPersistCleanup = true;
                        continue;
                    }
                    artistAliases[std::move(k)] = {std::move(v), cols[2]};
                }
            }
        }
        {
            persistedNegatives.clear();
            int64_t nowSec = NowEpochSec();
            std::ifstream in(WideToUtf8(dataDir + L"\\negative.tsv"), std::ios::binary);
            std::string line;
            while (std::getline(in, line)) {
                auto tab = line.find('\t');
                if (tab != std::string::npos) {
                    try {
                        int64_t exp = std::stoll(line.substr(tab + 1));
                        if (exp > nowSec) {
                            persistedNegatives[Utf8ToWide(line.substr(0, tab))] = exp;
                        }
                    } catch (...) {}
                }
            }
        }
        if (needPersistCleanup) {
            PersistLocked();
        }
    }

    static int64_t NowEpochSec() {
        return std::chrono::duration_cast<std::chrono::seconds>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
    }

    void PersistNegativeLocked() {
        if (dataDir.empty()) return;
        std::wstring tmp = dataDir + L"\\negative.tsv.tmp";
        std::wstring dst = dataDir + L"\\negative.tsv";
        std::ofstream out(WideToUtf8(tmp), std::ios::binary | std::ios::trunc);
        int64_t nowSec = NowEpochSec();
        for (const auto& [k, exp] : persistedNegatives) {
            if (exp > nowSec) {
                out << EscapeField(WideToUtf8(k)) << '\t' << exp << '\n';
            }
        }
        out.close();
        MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
    }

    void PersistLocked() {
        if (dataDir.empty()) return;
        {
            std::wstring tmp = dataDir + L"\\cache.tsv.tmp";
            std::wstring dst = dataDir + L"\\cache.tsv";
            std::ofstream out(WideToUtf8(tmp), std::ios::binary | std::ios::trunc);
            for (const auto& [k, v] : tracks) {
                out << EscapeField(WideToUtf8(k)) << '\t'
                    << EscapeField(v.language) << '\t'
                    << EscapeField(WideToUtf8(v.title)) << '\t'
                    << EscapeField(WideToUtf8(v.artist)) << '\t'
                    << EscapeField(WideToUtf8(v.album)) << '\t'
                    << EscapeField(v.trackId) << '\t'
                    << EscapeField(v.isrc) << '\n';
            }
            out.close();
            MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        {
            std::wstring tmp = dataDir + L"\\artists.tsv.tmp";
            std::wstring dst = dataDir + L"\\artists.tsv";
            std::ofstream out(WideToUtf8(tmp), std::ios::binary | std::ios::trunc);
            for (const auto& [k, v] : artistLangs) {
                out << EscapeField(WideToUtf8(k)) << '\t' << EscapeField(v) << '\n';
            }
            out.close();
            MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        {
            std::wstring tmp = dataDir + L"\\artist_aliases.tsv.tmp";
            std::wstring dst = dataDir + L"\\artist_aliases.tsv";
            std::ofstream out(WideToUtf8(tmp), std::ios::binary | std::ios::trunc);
            for (const auto& [k, v] : artistAliases) {
                out << EscapeField(WideToUtf8(k)) << '\t'
                    << EscapeField(WideToUtf8(v.first)) << '\t'
                    << EscapeField(v.second) << '\n';
            }
            out.close();
            MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    }

    bool TryGet(const std::wstring& key, ResolvedAlias& out) {
        std::lock_guard<std::mutex> lock(mtx);
        auto it = tracks.find(key);
        if (it == tracks.end()) return false;
        out = it->second;
        return true;
    }

    bool TryGetByTitleArtist(const std::wstring& rawTitle, const std::wstring& rawArtist, ResolvedAlias& out) {
        std::wstring nt = ToLowerW(TrimW(rawTitle));
        std::wstring na = ToLowerW(TrimW(rawArtist));
        if (nt.empty()) return false;
        std::wstring prefix = nt + L"|" + na + L"|";
        std::lock_guard<std::mutex> lock(mtx);
        auto exact = tracks.find(prefix);
        if (exact != tracks.end()) {
            out = exact->second;
            return true;
        }
        for (const auto& [k, v] : tracks) {
            if (k.rfind(prefix, 0) == 0) {
                out = v;
                return true;
            }
        }
        // Try via known artist alias (e.g. Necry Talkie -> ネクライトーキー)
        if (!na.empty()) {
            auto ait = artistAliases.find(na);
            if (ait != artistAliases.end() && !ait->second.first.empty()) {
                std::wstring mappedPrefix = nt + L"|" + ToLowerW(TrimW(ait->second.first)) + L"|";
                auto mex = tracks.find(mappedPrefix);
                if (mex != tracks.end()) {
                    out = mex->second;
                    return true;
                }
                for (const auto& [k, v] : tracks) {
                    if (k.rfind(mappedPrefix, 0) == 0) {
                        out = v;
                        return true;
                    }
                }
            }
            // Also check album-page resolutions cached with empty rawArtist ("smoke and blue||")
            // when title is specific (>= 6 chars) and actually translated/rewritten.
            if (nt.size() >= 6) {
                auto emp = tracks.find(nt + L"||");
                if (emp != tracks.end() && !emp->second.title.empty() &&
                    ToLowerW(TrimW(emp->second.title)) != nt) {
                    out = emp->second;
                    return true;
                }
            }
        }
        return false;
    }

    void Put(const std::wstring& key, const ResolvedAlias& val) {
        std::lock_guard<std::mutex> lock(mtx);
        tracks[key] = val;
        PersistLocked();
    }

    bool RememberArtistAlias(const std::wstring& rawArtist, const std::wstring& resolvedArtist, const std::string& lang) {
        std::wstring raw = TrimW(rawArtist);
        std::wstring val = TrimW(resolvedArtist);
        if (!IsValidArtistAliasMapping(raw, val)) return false;

        auto rawParts = SplitArtistTokens(raw);
        auto resParts = SplitArtistTokens(val);
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(mtx);
            if (rawParts.size() > 1 && rawParts.size() == resParts.size()) {
                for (size_t i = 0; i < rawParts.size(); ++i) {
                    if (!IsValidArtistAliasMapping(rawParts[i], resParts[i])) continue;
                    std::wstring pk = ToLowerW(rawParts[i]);
                    auto it = artistAliases.find(pk);
                    if (it == artistAliases.end() || it->second.first != resParts[i]) {
                        artistAliases[pk] = {resParts[i], lang};
                        changed = true;
                    }
                }
            }
            std::wstring key = ToLowerW(raw);
            auto it = artistAliases.find(key);
            if (it == artistAliases.end() || it->second.first != val) {
                artistAliases[key] = {val, lang};
                changed = true;
            }
            if (changed) PersistLocked();
        }
        return changed;
    }

    bool RememberArtistAliasesFromList(const std::vector<std::wstring>& rawArtists,
                                       const std::wstring& resolvedArtist,
                                       const std::string& lang) {
        if (rawArtists.empty() || resolvedArtist.empty()) return false;
        if (rawArtists.size() == 1) {
            return RememberArtistAlias(rawArtists[0], resolvedArtist, lang);
        }
        auto resParts = SplitArtistTokens(resolvedArtist);
        if (resParts.size() != rawArtists.size()) return false;
        bool changed = false;
        for (size_t i = 0; i < rawArtists.size(); ++i) {
            if (RememberArtistAlias(rawArtists[i], resParts[i], lang)) {
                changed = true;
            }
        }
        return changed;
    }

    bool TryGetArtistAlias(const std::wstring& rawArtist, std::wstring& outResolved, std::string& outLang) {
        std::wstring key = ToLowerW(TrimW(rawArtist));
        if (key.empty()) return false;
        std::lock_guard<std::mutex> lock(mtx);
        auto it = artistAliases.find(key);
        if (it == artistAliases.end()) return false;
        outResolved = it->second.first;
        outLang = it->second.second;
        return true;
    }

    void RememberAlbumAlias(const std::wstring& rawAlbum, const std::wstring& resolvedAlbum, const std::string& lang) {
        std::wstring key = ToLowerW(TrimW(rawAlbum));
        std::wstring val = TrimW(resolvedAlbum);
        if (key.empty() || val.empty() || ToLowerW(val) == key) return;
        std::lock_guard<std::mutex> lock(mtx);
        albumAliases[key] = {val, lang};
    }

    bool TryGetAlbumAlias(const std::wstring& rawAlbum, std::wstring& outResolved, std::string& outLang) {
        std::wstring key = ToLowerW(TrimW(rawAlbum));
        if (key.empty()) return false;
        std::lock_guard<std::mutex> lock(mtx);
        auto it = albumAliases.find(key);
        if (it == albumAliases.end()) return false;
        outResolved = it->second.first;
        outLang = it->second.second;
        return true;
    }

    void Remove(const std::wstring& key) {
        std::lock_guard<std::mutex> lock(mtx);
        if (tracks.erase(key) > 0) PersistLocked();
    }

    std::string GetArtistLang(const std::wstring& artist) {
        std::lock_guard<std::mutex> lock(mtx);
        auto it = artistLangs.find(ToLowerW(TrimW(artist)));
        return it == artistLangs.end() ? std::string() : it->second;
    }

    void RememberArtistLang(const std::wstring& artist, const std::string& lang) {
        std::wstring key = ToLowerW(TrimW(artist));
        if (key.empty() || lang.empty()) return;
        std::lock_guard<std::mutex> lock(mtx);
        auto it = artistLangs.find(key);
        if (it != artistLangs.end() && ScopeConfig::IsConflictingEnglishAliasForKnownLanguage(lang, it->second)) {
            return;
        }
        if (it == artistLangs.end() || it->second != lang) {
            artistLangs[key] = lang;
            PersistLocked();
        }
    }

    std::unordered_map<std::wstring, std::chrono::steady_clock::time_point> negativeEntries;
    std::unordered_map<std::wstring, int64_t> persistedNegatives;
    int pendingNegWrites = 0;

    bool IsNegativelyCached(const std::wstring& key) {
        std::lock_guard<std::mutex> lock(mtx);
        auto it = negativeEntries.find(key);
        if (it != negativeEntries.end()) {
            if (std::chrono::steady_clock::now() < it->second) return true;
            negativeEntries.erase(it);
        }
        auto pit = persistedNegatives.find(key);
        if (pit != persistedNegatives.end()) {
            if (NowEpochSec() < pit->second) return true;
            persistedNegatives.erase(pit);
        }
        return false;
    }

    void PutNegative(const std::wstring& key, bool isTransient) {
        std::lock_guard<std::mutex> lock(mtx);
        auto ttl = isTransient ? std::chrono::seconds(5) : std::chrono::hours(24);
        negativeEntries[key] = std::chrono::steady_clock::now() + ttl;
        if (!isTransient) {
            persistedNegatives[key] = NowEpochSec() + 7LL * 24 * 3600;
            if (++pendingNegWrites >= 5) {
                pendingNegWrites = 0;
                PersistNegativeLocked();
            }
        }
    }

    void FlushNegatives() {
        std::lock_guard<std::mutex> lock(mtx);
        if (pendingNegWrites > 0) {
            pendingNegWrites = 0;
            PersistNegativeLocked();
        }
    }

    void ClearNegative() {
        std::lock_guard<std::mutex> lock(mtx);
        negativeEntries.clear();
        persistedNegatives.clear();
        pendingNegWrites = 0;
        PersistNegativeLocked();
    }

    void PruneDisallowed(const ScopeConfig& cfg) {
        std::lock_guard<std::mutex> lock(mtx);
        negativeEntries.clear();
        bool changed = false;
        for (auto it = tracks.begin(); it != tracks.end();) {
            if (!cfg.IsAliasAllowed(it->second.language, it->second.title, it->second.artist)) {
                it = tracks.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        for (auto it = artistAliases.begin(); it != artistAliases.end();) {
            if (!cfg.IsLanguageAllowed(it->second.second)) {
                it = artistAliases.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        for (auto it = albumAliases.begin(); it != albumAliases.end();) {
            if (!cfg.IsLanguageAllowed(it->second.second)) {
                it = albumAliases.erase(it);
            } else {
                ++it;
            }
        }
        if (changed) PersistLocked();
    }

    void Clear() {
        std::lock_guard<std::mutex> lock(mtx);
        tracks.clear();
        artistLangs.clear();
        artistAliases.clear();
        albumAliases.clear();
        negativeEntries.clear();
        persistedNegatives.clear();
        pendingNegWrites = 0;
        PersistLocked();
        PersistNegativeLocked();
    }
};

TrackCache g_cache;

// ============================================================================
// Apple Music Web Catalog + iTunes Resolver
// ============================================================================

struct CatalogSong {
    std::string trackId;
    std::wstring title;
    std::wstring artist;
    std::wstring album;
    std::vector<std::wstring> genres;
    std::string isrc;
    int64_t durationMs = 0;
};

struct WebTokenCache {
    std::mutex mtx;
    std::string token;
    std::chrono::steady_clock::time_point expiresAt{};
    std::chrono::steady_clock::time_point retryAfter{};
};

WebTokenCache g_webToken;

std::string Base64UrlDecode(const std::string& input) {
    static const int8_t kTable[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,62,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,63,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };
    std::string out;
    int val = 0, valb = -8;
    for (unsigned char c : input) {
        int d = kTable[c];
        if (d == -1) continue;
        val = (val << 6) + d;
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<char>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

bool IsJwtChar(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

std::string ExtractEs256Jwt(const std::string& js) {
    size_t pos = 0;
    while ((pos = js.find("eyJ", pos)) != std::string::npos) {
        size_t i = pos;
        while (i < js.size() && IsJwtChar(js[i])) i++;
        if (i - pos >= 12 && i < js.size() && js[i] == '.') {
            size_t dot1 = i++;
            size_t seg2Start = i;
            while (i < js.size() && IsJwtChar(js[i])) i++;
            if (i - seg2Start >= 20 && i < js.size() && js[i] == '.') {
                size_t seg3Start = ++i;
                while (i < js.size() && IsJwtChar(js[i])) i++;
                if (i - seg3Start >= 20) {
                    std::string header = Base64UrlDecode(js.substr(pos, dot1 - pos));
                    if (ContainsAsciiCI(header, "ES256")) {
                        return js.substr(pos, i - pos);
                    }
                }
            }
        }
        pos += 3;
    }
    return {};
}

std::string GetPublicWebToken() {
    auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(g_webToken.mtx);
        if (!g_webToken.token.empty() && now < g_webToken.expiresAt) return g_webToken.token;
        if (now < g_webToken.retryAfter) return {};
    }

    static std::mutex fetchMtx;
    std::lock_guard<std::mutex> fetchLock(fetchMtx);
    now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(g_webToken.mtx);
        if (!g_webToken.token.empty() && now < g_webToken.expiresAt) return g_webToken.token;
        if (now < g_webToken.retryAfter) return {};
    }

    auto htmlResp = HttpGet(L"music.apple.com", L"/us/browse");
    if (htmlResp.statusCode != 200 || htmlResp.body.empty()) {
        std::lock_guard<std::mutex> lock(g_webToken.mtx);
        g_webToken.retryAfter = now + std::chrono::minutes(5);
        LogDebug(L"[Catalog] 获取 music.apple.com 失败，将降级使用 iTunes API");
        return {};
    }

    std::vector<std::string> jsPaths;
    auto collectPaths = [&](const std::string& prefix) {
        size_t pos = 0;
        while ((pos = htmlResp.body.find(prefix, pos)) != std::string::npos) {
            size_t end = pos;
            while (end < htmlResp.body.size() && htmlResp.body[end] != '"' && htmlResp.body[end] != '\'' && htmlResp.body[end] != ' ') {
                end++;
            }
            std::string path = htmlResp.body.substr(pos, end - pos);
            if (path.size() > 3 && path.compare(path.size() - 3, 3, ".js") == 0) {
                if (std::find(jsPaths.begin(), jsPaths.end(), path) == jsPaths.end()) {
                    jsPaths.push_back(path);
                }
            }
            pos = end;
            if (jsPaths.size() >= 5) break;
        }
    };
    collectPaths("/assets/index");
    if (jsPaths.empty()) collectPaths("/assets/");

    for (const auto& path : jsPaths) {
        auto jsResp = HttpGet(L"music.apple.com", Utf8ToWide(path));
        if (jsResp.statusCode != 200 || jsResp.body.empty()) continue;
        std::string jwt = ExtractEs256Jwt(jsResp.body);
        if (!jwt.empty()) {
            std::lock_guard<std::mutex> lock(g_webToken.mtx);
            g_webToken.token = jwt;
            g_webToken.expiresAt = std::chrono::steady_clock::now() + std::chrono::hours(6);
            LogDebug(L"[Catalog] 已获取 Apple Music 网页目录匿名 Token");
            return jwt;
        }
    }

    std::lock_guard<std::mutex> lock(g_webToken.mtx);
    g_webToken.retryAfter = std::chrono::steady_clock::now() + std::chrono::minutes(10);
    LogDebug(L"[Catalog] 未能提取 Apple Music 匿名 Token，将降级使用 iTunes API");
    return {};
}

std::optional<CatalogSong> ParseWebSong(const JsonValue& item) {
    std::string id = item.GetString("id");
    const auto* attrs = item.Get("attributes");
    if (id.empty() || !attrs || attrs->type != JsonValue::Type::Object) return std::nullopt;
    CatalogSong s;
    s.trackId = id;
    s.title = Utf8ToWide(attrs->GetString("name"));
    s.artist = Utf8ToWide(attrs->GetString("artistName"));
    s.album = Utf8ToWide(attrs->GetString("albumName"));
    s.isrc = attrs->GetString("isrc");
    s.durationMs = attrs->GetInt64("durationInMillis", 0);
    if (const auto* gArr = attrs->Get("genreNames"); gArr && gArr->type == JsonValue::Type::Array) {
        for (const auto& g : gArr->arrVal) {
            if (g.type == JsonValue::Type::String && !g.strVal.empty()) {
                s.genres.push_back(Utf8ToWide(g.strVal));
            }
        }
    }
    if (s.title.empty()) return std::nullopt;
    return s;
}

std::atomic<bool> g_unloading{false};

struct SearchRateLimiter {
    std::mutex mtx;
    std::chrono::steady_clock::time_point nextWebSearch{};
    std::chrono::steady_clock::time_point webBackoffUntil{};
    std::chrono::steady_clock::time_point itunesBackoffUntil{};
} g_searchLimiter;

thread_local bool t_lastSearchRateLimited = false;

bool PaceWebSearchOrSkip() {
    std::chrono::steady_clock::time_point waitUntil;
    {
        std::lock_guard<std::mutex> lock(g_searchLimiter.mtx);
        auto now = std::chrono::steady_clock::now();
        if (now < g_searchLimiter.webBackoffUntil) {
            t_lastSearchRateLimited = true;
            return false;
        }
        if (g_searchLimiter.nextWebSearch > now) {
            waitUntil = g_searchLimiter.nextWebSearch;
            g_searchLimiter.nextWebSearch += std::chrono::milliseconds(650);
        } else {
            waitUntil = now;
            g_searchLimiter.nextWebSearch = now + std::chrono::milliseconds(650);
        }
    }
    auto now = std::chrono::steady_clock::now();
    if (waitUntil > now) {
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(waitUntil - now).count();
        if (ms > 0 && ms <= 5000 && !g_unloading.load()) {
            Sleep(static_cast<DWORD>(ms));
        }
    }
    return !g_unloading.load();
}

std::vector<CatalogSong> SearchWebCatalog(
    const std::wstring& term, const std::string& storefront, const std::string& lang, int limit) {
    if (!PaceWebSearchOrSkip()) return {};
    std::string token = GetPublicWebToken();
    if (token.empty()) return {};

    std::string path = "/v1/catalog/" + UrlEncodeUtf8(storefront) +
                       "/search?term=" + UrlEncodeUtf8(WideToUtf8(term)) +
                       "&types=songs&limit=" + std::to_string(limit);
    if (!lang.empty()) path += "&l=" + UrlEncodeUtf8(lang);

    std::wstring headers = L"Authorization: Bearer " + Utf8ToWide(token) +
                           L"\r\nOrigin: https://music.apple.com\r\nReferer: https://music.apple.com/\r\n";
    auto resp = HttpGet(L"amp-api.music.apple.com", Utf8ToWide(path), headers);
    if (resp.statusCode == 401) {
        std::lock_guard<std::mutex> lock(g_webToken.mtx);
        g_webToken.token.clear();
        return {};
    }
    if (resp.statusCode == 429) {
        t_lastSearchRateLimited = true;
        bool shouldLog = false;
        {
            std::lock_guard<std::mutex> lock(g_searchLimiter.mtx);
            auto now = std::chrono::steady_clock::now();
            if (now >= g_searchLimiter.webBackoffUntil) {
                shouldLog = true;
            }
            g_searchLimiter.webBackoffUntil = now + std::chrono::seconds(15);
        }
        if (shouldLog) LogDebug(L"[Catalog] Web Search 触发限流 (HTTP 429)，暂缓 15 秒");
        return {};
    }
    if (resp.statusCode != 200 || resp.body.empty()) return {};

    JsonValue root;
    if (!JsonParser(resp.body).Parse(root)) return {};
    std::vector<CatalogSong> out;
    if (const auto* results = root.Get("results")) {
        if (const auto* songs = results->Get("songs")) {
            if (const auto* data = songs->Get("data"); data && data->type == JsonValue::Type::Array) {
                for (const auto& item : data->arrVal) {
                    if (auto parsed = ParseWebSong(item)) out.push_back(std::move(*parsed));
                }
            }
        }
    }
    return out;
}

std::vector<CatalogSong> FetchWebCatalogSongs(const std::string& path) {
    std::string token = GetPublicWebToken();
    if (token.empty()) return {};

    std::wstring headers = L"Authorization: Bearer " + Utf8ToWide(token) +
                           L"\r\nOrigin: https://music.apple.com\r\nReferer: https://music.apple.com/\r\n";
    auto resp = HttpGet(L"amp-api.music.apple.com", Utf8ToWide(path), headers);
    if (resp.statusCode == 401) {
        std::lock_guard<std::mutex> lock(g_webToken.mtx);
        g_webToken.token.clear();
        return {};
    }
    if (resp.statusCode == 429) {
        t_lastSearchRateLimited = true;
        return {};
    }
    if (resp.statusCode != 200 || resp.body.empty()) return {};

    JsonValue root;
    if (!JsonParser(resp.body).Parse(root)) return {};
    std::vector<CatalogSong> out;
    if (const auto* data = root.Get("data"); data && data->type == JsonValue::Type::Array) {
        for (const auto& item : data->arrVal) {
            if (auto parsed = ParseWebSong(item)) out.push_back(std::move(*parsed));
        }
    }
    return out;
}

std::optional<CatalogSong> FetchWebCatalogSingle(const std::string& path) {
    auto list = FetchWebCatalogSongs(path);
    if (list.empty()) return std::nullopt;
    return list[0];
}

std::vector<CatalogSong> ParseItunesResults(const std::string& body) {
    std::vector<CatalogSong> out;
    JsonValue root;
    if (!JsonParser(body).Parse(root)) return out;
    const auto* results = root.Get("results");
    if (!results || results->type != JsonValue::Type::Array) return out;
    for (const auto& item : results->arrVal) {
        std::string wt = item.GetString("wrapperType");
        if (!wt.empty() && ToLowerAscii(wt) != "track") continue;
        int64_t tid = item.GetInt64("trackId", 0);
        if (tid <= 0) continue;
        CatalogSong s;
        s.trackId = std::to_string(tid);
        s.title = Utf8ToWide(item.GetString("trackName"));
        s.artist = Utf8ToWide(item.GetString("artistName"));
        s.album = Utf8ToWide(item.GetString("collectionName"));
        std::string g = item.GetString("primaryGenreName");
        if (!g.empty()) s.genres.push_back(Utf8ToWide(g));
        s.durationMs = item.GetInt64("trackTimeMillis", 0);
        if (!s.title.empty()) out.push_back(std::move(s));
    }
    return out;
}

std::vector<CatalogSong> SearchItunes(
    const std::wstring& term, const std::string& country, const std::string& lang, int limit) {
    {
        std::lock_guard<std::mutex> lock(g_searchLimiter.mtx);
        if (std::chrono::steady_clock::now() < g_searchLimiter.itunesBackoffUntil) {
            t_lastSearchRateLimited = true;
            return {};
        }
    }
    std::string path = "/search?term=" + UrlEncodeUtf8(WideToUtf8(term)) +
                       "&country=" + UrlEncodeUtf8(country) +
                       "&entity=song&limit=" + std::to_string(limit);
    if (!lang.empty()) path += "&lang=" + UrlEncodeUtf8(lang);
    auto resp = HttpGet(L"itunes.apple.com", Utf8ToWide(path));
    if (resp.statusCode == 403 || resp.statusCode == 429) {
        t_lastSearchRateLimited = true;
        bool shouldLog = false;
        {
            std::lock_guard<std::mutex> lock(g_searchLimiter.mtx);
            auto now = std::chrono::steady_clock::now();
            if (now >= g_searchLimiter.itunesBackoffUntil) {
                shouldLog = true;
            }
            g_searchLimiter.itunesBackoffUntil = now + std::chrono::seconds(45);
        }
        if (shouldLog) LogDebug(L"[Catalog] iTunes Search 触发限流 (HTTP " + std::to_wstring(resp.statusCode) + L")，暂缓 45 秒");
        return {};
    }
    if (resp.statusCode != 200 || resp.body.empty()) return {};
    return ParseItunesResults(resp.body);
}

std::optional<CatalogSong> LookupItunes(
    const std::string& trackId, const std::string& country, const std::string& lang) {
    std::string path = "/lookup?id=" + UrlEncodeUtf8(trackId) +
                       "&country=" + UrlEncodeUtf8(country) +
                       "&lang=" + UrlEncodeUtf8(lang);
    auto resp = HttpGet(L"itunes.apple.com", Utf8ToWide(path));
    if (resp.statusCode != 200 || resp.body.empty()) return std::nullopt;
    auto list = ParseItunesResults(resp.body);
    for (auto& item : list) {
        if (item.trackId == trackId) return item;
    }
    return std::nullopt;
}

std::wstring NormalizeComparableW(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        wchar_t lc = static_cast<wchar_t>(towlower(c));
        if (iswalnum(lc) || ScopeConfig::IsKanaChar(lc) || ScopeConfig::IsHanChar(lc) || ScopeConfig::IsHangulChar(lc)) {
            out.push_back(lc);
        }
    }
    return out;
}

std::wstring StripAlbumSuffix(const std::wstring& s) {
    std::wstring t = TrimW(s);
    auto endsWithCI = [&](const std::wstring& suffix) {
        if (t.size() < suffix.size()) return false;
        return ToLowerW(t.substr(t.size() - suffix.size())) == suffix;
    };
    if (endsWithCI(L" - single")) return TrimW(t.substr(0, t.size() - 9));
    if (endsWithCI(L" - ep")) return TrimW(t.substr(0, t.size() - 5));
    return t;
}

std::optional<CatalogSong> SelectBestCandidate(
    const std::wstring& title, const std::wstring& artist, const std::wstring& album, int64_t durationMs,
    const std::vector<CatalogSong>& candidates, bool allowCrossScriptArtist = true) {
    if (candidates.empty()) return std::nullopt;
    std::wstring nTitle = NormalizeComparableW(title);
    std::wstring nArtist = NormalizeComparableW(artist);
    std::wstring nAlbum = NormalizeComparableW(StripAlbumSuffix(album));
    bool tCjk = ScopeConfig::ContainsCjkKanaOrHangul(title);
    bool aCjk = ScopeConfig::ContainsCjkKanaOrHangul(artist);

    int bestScore = -9999;
    const CatalogSong* best = nullptr;

    for (size_t i = 0; i < candidates.size(); i++) {
        const auto& c = candidates[i];
        int score = 0;
        int posSignals = 0;
        bool artistMatched = false;
        bool albumOrDurMatched = false;

        std::wstring cTitle = NormalizeComparableW(c.title);
        std::wstring cArtist = NormalizeComparableW(c.artist);
        std::wstring cAlbum = NormalizeComparableW(StripAlbumSuffix(c.album));

        if (!nTitle.empty() && cTitle == nTitle) {
            score += 60; posSignals++;
        } else if (!nTitle.empty() && !cTitle.empty() &&
                   (cTitle.find(nTitle) != std::wstring::npos || nTitle.find(cTitle) != std::wstring::npos)) {
            score += 35; posSignals++;
        } else if (tCjk != ScopeConfig::ContainsCjkKanaOrHangul(c.title)) {
            score += 0;
        } else {
            score -= 30;
        }

        if (!nArtist.empty() && !cArtist.empty()) {
            if (cArtist == nArtist) {
                score += 45; posSignals++; artistMatched = true;
            } else if (cArtist.find(nArtist) != std::wstring::npos || nArtist.find(cArtist) != std::wstring::npos) {
                score += 25; posSignals++; artistMatched = true;
            } else if (allowCrossScriptArtist && aCjk != ScopeConfig::ContainsCjkKanaOrHangul(c.artist)) {
                score += 0;
            } else {
                score -= 25;
            }
        }

        if (!nAlbum.empty() && !cAlbum.empty()) {
            if (cAlbum == nAlbum) { score += 25; posSignals++; albumOrDurMatched = true; }
            else if (cAlbum.find(nAlbum) != std::wstring::npos || nAlbum.find(cAlbum) != std::wstring::npos) {
                score += 12; posSignals++; albumOrDurMatched = true;
            }
        }

        if (durationMs > 1000 && c.durationMs > 1000) {
            int64_t diff = std::llabs(durationMs - c.durationMs);
            if (diff <= 2500) { score += 35; posSignals++; albumOrDurMatched = true; }
            else if (diff <= 5000) { score += 18; posSignals++; albumOrDurMatched = true; }
            else if (diff >= 20000) { score -= 20; }
        }

        if (!nArtist.empty() && !artistMatched && !albumOrDurMatched) {
            if (!allowCrossScriptArtist || nTitle.size() <= 4) {
                continue;
            }
        }

        if (i == 0) score += 15;
        else if (i == 1) score += 8;
        else if (i == 2) score += 4;

        if (posSignals > 0 && score > bestScore) {
            bestScore = score;
            best = &c;
        }
    }

    if (best && bestScore >= 25) return *best;
    return std::nullopt;
}

std::pair<std::string, std::string> DefaultLangForStorefront(const std::string& sf) {
    if (sf == "cn") return {"zh-Hans-CN", "zh_cn"};
    if (sf == "hk") return {"zh-Hant-HK", "zh_hk"};
    if (sf == "tw") return {"zh-Hant-TW", "zh_tw"};
    if (sf == "jp") return {"ja-JP", "ja_jp"};
    if (sf == "kr") return {"ko-KR", "ko_kr"};
    return {"en-US", "en_us"};
}

std::optional<std::pair<std::string, std::string>> StorefrontForTargetLang(const std::string& lang) {
    std::string n = ToLowerAscii(TrimUtf8(lang));
    if (n == "ja" || n.rfind("ja-", 0) == 0) return std::make_pair("jp", "ja_jp");
    if (n == "ko" || n.rfind("ko-", 0) == 0) return std::make_pair("kr", "ko_kr");
    if (n == "zh" || n.rfind("zh-", 0) == 0) return std::make_pair("cn", "zh_cn");
    if (n == "en" || n.rfind("en-", 0) == 0) return std::make_pair("us", "en_us");
    return std::nullopt;
}

bool IsAliasAcceptable(
    const ResolvedAlias& alias, const std::wstring& normTitle, const std::wstring& normArtist, const ScopeConfig& cfg) {
    if (!cfg.IsAliasAllowed(alias.language, alias.title, alias.artist)) return false;
    std::string knownLang = g_cache.GetArtistLang(normArtist);
    if (ScopeConfig::IsConflictingEnglishAliasForKnownLanguage(alias.language, knownLang)) return false;
    if (ScopeConfig::IsSuspiciousJapaneseLatinFallback(alias.language, alias.title, normTitle)) return false;
    if (ScopeConfig::IsEnglishLanguage(alias.language)) {
        return ScopeConfig::IsConfidentEnglishSongAlias(alias.title, alias.artist, normTitle, normArtist);
    }
    if (ScopeConfig::IsJapaneseLanguage(alias.language)) {
        bool hasJp = ScopeConfig::ContainsKana(alias.title) || ScopeConfig::ContainsKana(alias.artist) ||
                     ScopeConfig::ContainsHan(alias.title) || ScopeConfig::ContainsHan(alias.artist);
        bool artistRestore = ScopeConfig::IsConfidentJapaneseArtistRestoreAlias(
            alias.title, alias.artist, normTitle, normArtist);
        return hasJp || artistRestore;
    }
    return true;
}

std::optional<ResolvedAlias> ResolveFromAccountSong(
    const CatalogSong& accountSong, const std::wstring& origTitle, const std::wstring& origArtist,
    const std::string& knownArtistLang, const ScopeConfig& cfg);

std::optional<ResolvedAlias> ResolveOriginalTrack(
    const std::wstring& title, const std::wstring& artist, const std::wstring& album,
    int64_t durationMs, const ScopeConfig& cfg) {

    std::string knownArtistLang = g_cache.GetArtistLang(artist);
    bool isJpCtx = ScopeConfig::IsJapaneseLanguage(knownArtistLang) ||
                   ScopeConfig::ContainsKana(title) ||
                   ScopeConfig::ContainsKana(artist) ||
                   ScopeConfig::ContainsKana(album);

    bool shouldProbeJpHanArtist = cfg.allowJapanese && cfg.restoreJapaneseHanTitles &&
                                  ScopeConfig::ContainsHan(artist) &&
                                  !ScopeConfig::ContainsKana(artist) &&
                                  !ScopeConfig::ContainsHangul(artist) &&
                                  isJpCtx;

    bool shouldProbe = cfg.ShouldCorrectTitle(title) ||
                       cfg.ShouldProbeEnglishCandidate(title, artist) ||
                       cfg.ShouldProbeJapaneseHanCandidate(title, artist, isJpCtx) ||
                       shouldProbeJpHanArtist ||
                       (!TrimW(artist).empty() && cfg.ShouldCorrectTitle(artist));
    if (!shouldProbe) {
        LogDebug(L"[跳过] 策略不需要探测: " + title + L" - " + artist);
        return std::nullopt;
    }

    std::string sf = cfg.NormalizedStorefront();
    auto [webLang, itunesLang] = DefaultLangForStorefront(sf);
    std::wstring query = artist.empty() ? title : (title + L" " + artist);

    std::optional<CatalogSong> accountSong;
    bool webRateLimited = false;
    if (cfg.enableWebCatalogApi) {
        auto webCands = SearchWebCatalog(query, sf, webLang, 10);
        webRateLimited = t_lastSearchRateLimited;
        if (!webCands.empty()) {
            accountSong = SelectBestCandidate(title, artist, album, durationMs, webCands, /*allowCrossScriptArtist=*/true);
        } else if (!webRateLimited && !artist.empty()) {
            webCands = SearchWebCatalog(title, sf, webLang, 10);
            accountSong = SelectBestCandidate(title, artist, album, durationMs, webCands, /*allowCrossScriptArtist=*/false);
        }
        if (accountSong) {
            LogDebug(L"[Catalog] Web API 命中: id=" + Utf8ToWide(accountSong->trackId) +
                     L", isrc=" + Utf8ToWide(accountSong->isrc));
        }
    }

    if (!accountSong) {
        auto cands = SearchItunes(query, sf, itunesLang, 10);
        if (cands.empty() && !t_lastSearchRateLimited && durationMs > 1000) {
            cands = SearchItunes(query, sf, "", 10);
            if (cands.empty() && !t_lastSearchRateLimited && !artist.empty()) cands = SearchItunes(title, sf, itunesLang, 10);
            if (cands.empty() && !t_lastSearchRateLimited && sf != "us") cands = SearchItunes(query, "us", "en_us", 10);
            if (cands.empty() && !t_lastSearchRateLimited && cfg.allowJapanese && sf != "jp") {
                cands = SearchItunes(query, "jp", "ja_jp", 10);
            }
        }
        accountSong = SelectBestCandidate(title, artist, album, durationMs, cands, /*allowCrossScriptArtist=*/true);
        if (accountSong && cfg.enableWebCatalogApi && accountSong->isrc.empty()) {
            if (auto enriched = FetchWebCatalogSingle("/v1/catalog/" + sf + "/songs/" + accountSong->trackId + "?l=" + webLang)) {
                if (!enriched->isrc.empty()) accountSong->isrc = enriched->isrc;
                if (!enriched->genres.empty()) accountSong->genres = enriched->genres;
            }
        }
    }

    if (!accountSong) {
        if (!t_lastSearchRateLimited) {
            LogDebug(L"[Catalog] 未找到匹配曲目: " + query);
        }
        return std::nullopt;
    }

    return ResolveFromAccountSong(*accountSong, title, artist, knownArtistLang, cfg);
}

bool IsAllDigitsAscii(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

std::optional<ResolvedAlias> ResolveFromAccountSong(
    const CatalogSong& accountSong, const std::wstring& origTitle, const std::wstring& origArtist,
    const std::string& knownArtistLang, const ScopeConfig& cfg) {

    const std::wstring& title = origTitle.empty() ? accountSong.title : origTitle;
    const std::wstring& artist = origArtist.empty() ? accountSong.artist : origArtist;

    // Determine target original language
    if (ScopeConfig::HasConflictingRegionalEvidence(accountSong.genres, accountSong.isrc)) {
        LogDebug(L"[跳过] 地区流派与 ISRC 冲突: " + title + L" - " + artist);
        return std::nullopt;
    }

    std::string targetLang = cfg.InferOriginalLanguage(accountSong.genres, accountSong.isrc);
    if (targetLang.empty() && !knownArtistLang.empty() && cfg.IsLanguageAllowed(knownArtistLang)) {
        targetLang = knownArtistLang;
    }
    if (targetLang.empty()) {
        targetLang = cfg.InferAlbumOriginalLanguage(accountSong.genres, title, artist);
    }
    if (targetLang.empty() && cfg.allowJapanese && !ScopeConfig::ContainsCjkKanaOrHangul(accountSong.title)) {
        bool hasCnKr = false;
        for (const auto& g : accountSong.genres) if (ScopeConfig::IsChineseOrKoreanGenre(g)) hasCnKr = true;
        if (!hasCnKr) targetLang = "ja-JP";
    }

    if (targetLang.empty() || !cfg.IsLanguageAllowed(targetLang)) return std::nullopt;
    if (ScopeConfig::IsConflictingEnglishAliasForKnownLanguage(targetLang, knownArtistLang)) return std::nullopt;
    // Never rewrite a track whose original title/artist already has CJK/Kana/Hangul into en-US
    if (targetLang.rfind("en", 0) == 0 &&
        (ScopeConfig::ContainsCjkKanaOrHangul(origArtist) || ScopeConfig::ContainsCjkKanaOrHangul(origTitle))) {
        return std::nullopt;
    }

    auto mapping = StorefrontForTargetLang(targetLang);
    if (!mapping) return std::nullopt;
    auto [targetSf, targetItunesLang] = *mapping;

    std::optional<CatalogSong> localized;
    if (cfg.enableWebCatalogApi) {
        localized = FetchWebCatalogSingle("/v1/catalog/" + targetSf + "/songs/" + accountSong.trackId + "?l=" + targetLang);
        if (!accountSong.isrc.empty() &&
            (!localized || ScopeConfig::IsSuspiciousJapaneseLatinFallback(targetLang, localized->title, accountSong.title))) {
            auto isrcCands = FetchWebCatalogSongs("/v1/catalog/" + targetSf + "/songs?filter[isrc]=" +
                                                  UrlEncodeUtf8(accountSong.isrc) + "&l=" + targetLang);
            std::wstring normAccAlbum = NormalizeComparableW(StripAlbumSuffix(accountSong.album));
            int bestScore = -9999;
            const CatalogSong* bestIsrc = nullptr;
            for (const auto& c : isrcCands) {
                if (ScopeConfig::IsSuspiciousJapaneseLatinFallback(targetLang, c.title, accountSong.title)) continue;
                int score = 0;
                if (!accountSong.trackId.empty() && accountSong.trackId == c.trackId) score += 80;
                std::wstring cAlbum = NormalizeComparableW(StripAlbumSuffix(c.album));
                if (!normAccAlbum.empty() && !cAlbum.empty()) {
                    if (cAlbum == normAccAlbum) score += 45;
                    else if (cAlbum.find(normAccAlbum) != std::wstring::npos || normAccAlbum.find(cAlbum) != std::wstring::npos) score += 22;
                }
                if (accountSong.durationMs > 1000 && c.durationMs > 1000) {
                    int64_t diff = std::llabs(accountSong.durationMs - c.durationMs);
                    if (diff <= 2500) score += 30;
                    else if (diff <= 8000) score += 18;
                    else if (diff <= 15000) score += 8;
                    else score -= 25;
                }
                if (ScopeConfig::IsJapaneseLanguage(targetLang)) {
                    if (ScopeConfig::ContainsKana(c.title) || ScopeConfig::ContainsKana(c.artist)) score += 20;
                    else if (ScopeConfig::ContainsHan(c.title) || ScopeConfig::ContainsHan(c.artist)) score += 10;
                }
                if (score > bestScore) {
                    bestScore = score;
                    bestIsrc = &c;
                }
            }
            if (bestIsrc) {
                localized = *bestIsrc;
                LogDebug(L"[Catalog] ISRC 多版本消歧命中: " + localized->title + L" - " + localized->artist);
            }
        }

        if (!localized && targetSf != "us") {
            auto usLocalized = FetchWebCatalogSingle("/v1/catalog/us/songs/" + accountSong.trackId + "?l=" + targetLang);
            if (usLocalized && !ScopeConfig::IsSuspiciousJapaneseLatinFallback(targetLang, usLocalized->title, accountSong.title)) {
                localized = std::move(usLocalized);
                LogDebug(L"[Catalog] US 全球兜底命中: " + localized->title + L" - " + localized->artist);
            }
        }
    }

    if (!localized) {
        localized = LookupItunes(accountSong.trackId, targetSf, targetItunesLang);
    }

    if (!localized && !accountSong.title.empty()) {
        std::wstring q = accountSong.artist.empty() ? accountSong.title : (accountSong.title + L" " + accountSong.artist);
        std::vector<CatalogSong> targetCands;
        if (cfg.enableWebCatalogApi) targetCands = SearchWebCatalog(q, targetSf, targetLang, 8);
        if (targetCands.empty()) targetCands = SearchItunes(q, targetSf, targetItunesLang, 8);
        localized = SelectBestCandidate(accountSong.title, accountSong.artist, accountSong.album, accountSong.durationMs, targetCands);
    }

    if (!localized) return std::nullopt;

    ResolvedAlias alias;
    alias.language = targetLang;
    alias.title = localized->title;
    alias.artist = localized->artist;
    alias.album = localized->album;
    alias.trackId = localized->trackId;
    alias.isrc = !localized->isrc.empty() ? localized->isrc : accountSong.isrc;

    if (!IsAliasAcceptable(alias, title, artist, cfg)) {
        LogDebug(L"[过滤] 别名未通过校验: " + alias.title + L" - " + alias.artist);
        return std::nullopt;
    }

    return alias;
}

std::optional<ResolvedAlias> ResolveSongByAdamId(
    const std::string& adamId, const std::wstring& rawTitle, const std::wstring& rawArtist,
    const std::wstring& rawAlbum, const ScopeConfig& cfg) {

    if (!IsAllDigitsAscii(adamId)) return std::nullopt;

    std::string knownArtistLang = rawArtist.empty() ? std::string() : g_cache.GetArtistLang(rawArtist);
    bool isJpCtx = ScopeConfig::IsJapaneseLanguage(knownArtistLang) ||
                   ScopeConfig::ContainsKana(rawTitle) ||
                   ScopeConfig::ContainsKana(rawArtist) ||
                   ScopeConfig::ContainsKana(rawAlbum);
    bool shouldProbeJpHanArtist = cfg.allowJapanese && cfg.restoreJapaneseHanTitles &&
                                  ScopeConfig::ContainsHan(rawArtist) &&
                                  !ScopeConfig::ContainsKana(rawArtist) &&
                                  !ScopeConfig::ContainsHangul(rawArtist) &&
                                  isJpCtx;
    bool shouldProbe = cfg.ShouldCorrectTitle(rawTitle) ||
                       cfg.ShouldProbeEnglishCandidate(rawTitle, rawArtist) ||
                       cfg.ShouldProbeJapaneseHanCandidate(rawTitle, rawArtist, isJpCtx) ||
                       shouldProbeJpHanArtist ||
                       (!TrimW(rawArtist).empty() && cfg.ShouldCorrectTitle(rawArtist));
    if (!shouldProbe) {
        return std::nullopt;
    }

    std::string sf = cfg.NormalizedStorefront();
    auto [webLang, itunesLang] = DefaultLangForStorefront(sf);

    std::optional<CatalogSong> accountSong;
    if (cfg.enableWebCatalogApi) {
        accountSong = FetchWebCatalogSingle("/v1/catalog/" + sf + "/songs/" + adamId + "?l=" + webLang);
    }
    if (!accountSong) {
        accountSong = LookupItunes(adamId, sf, itunesLang);
    }
    if (!accountSong) {
        return std::nullopt;
    }

    if (knownArtistLang.empty() && !accountSong->artist.empty()) {
        knownArtistLang = g_cache.GetArtistLang(accountSong->artist);
    }
    return ResolveFromAccountSong(*accountSong, rawTitle.empty() ? accountSong->title : rawTitle,
                                  rawArtist.empty() ? accountSong->artist : rawArtist, knownArtistLang, cfg);
}

std::optional<ResolvedAlias> ResolveAlbumByAdamId(
    const std::string& adamId, const std::wstring& rawAlbumTitle, const std::wstring& rawArtist,
    const ScopeConfig& cfg) {

    if (!IsAllDigitsAscii(adamId) || !cfg.enableWebCatalogApi) return std::nullopt;

    std::string knownArtistLang = rawArtist.empty() ? std::string() : g_cache.GetArtistLang(rawArtist);
    bool isJpCtx = ScopeConfig::IsJapaneseLanguage(knownArtistLang) ||
                   ScopeConfig::ContainsKana(rawAlbumTitle) ||
                   ScopeConfig::ContainsKana(rawArtist);
    bool shouldProbe = cfg.ShouldCorrectTitle(rawAlbumTitle) ||
                       cfg.ShouldProbeEnglishCandidate(rawAlbumTitle, rawArtist) ||
                       cfg.ShouldProbeJapaneseHanCandidate(rawAlbumTitle, rawArtist, isJpCtx) ||
                       (!TrimW(rawArtist).empty() && cfg.ShouldCorrectTitle(rawArtist));
    if (!shouldProbe) return std::nullopt;

    std::string sf = cfg.NormalizedStorefront();
    auto [webLang, itunesLang] = DefaultLangForStorefront(sf);
    auto accountAlbum = FetchWebCatalogSingle("/v1/catalog/" + sf + "/albums/" + adamId + "?l=" + webLang);
    if (!accountAlbum) return std::nullopt;

    std::wstring accTitle = rawAlbumTitle.empty() ? accountAlbum->title : rawAlbumTitle;
    std::wstring accArtist = rawArtist.empty() ? accountAlbum->artist : rawArtist;
    if (knownArtistLang.empty() && !accArtist.empty()) {
        knownArtistLang = g_cache.GetArtistLang(accArtist);
    }

    std::string targetLang = cfg.InferAlbumOriginalLanguage(accountAlbum->genres, accTitle, accArtist);
    if (targetLang.empty() && !knownArtistLang.empty() && cfg.IsLanguageAllowed(knownArtistLang)) {
        targetLang = knownArtistLang;
    }
    if (targetLang.empty() || !cfg.IsLanguageAllowed(targetLang)) return std::nullopt;
    if (ScopeConfig::IsConflictingEnglishAliasForKnownLanguage(targetLang, knownArtistLang)) return std::nullopt;

    // Prevent rewriting Asian/CJK-titled albums by Latin-named bands (e.g. FLOWER FLOWER "色 - EP",
    // Creepy Nuts "堕天 - Daten - Single", DSPS "时间的产物") into en-US romanization/translation.
    if (ScopeConfig::IsEnglishLanguage(targetLang) &&
        ScopeConfig::ContainsHan(accTitle) &&
        !ScopeConfig::ContainsHan(accArtist)) {
        return std::nullopt;
    }

    auto mapping = StorefrontForTargetLang(targetLang);
    if (!mapping) return std::nullopt;
    auto [targetSf, targetItunesLang] = *mapping;

    auto localized = FetchWebCatalogSingle("/v1/catalog/" + targetSf + "/albums/" + adamId + "?l=" + targetLang);
    if (!localized && targetSf != "us") {
        localized = FetchWebCatalogSingle("/v1/catalog/us/albums/" + adamId + "?l=" + targetLang);
    }
    if (!localized || localized->title.empty()) return std::nullopt;
    if (ScopeConfig::IsSuspiciousJapaneseLatinFallback(targetLang, localized->title, accTitle)) return std::nullopt;

    ResolvedAlias alias;
    alias.language = targetLang;
    alias.title = localized->title;
    alias.artist = localized->artist;
    alias.album = localized->title;
    alias.trackId = adamId;

    if (!IsAliasAcceptable(alias, accTitle, accArtist, cfg)) {
        return std::nullopt;
    }
    return alias;
}

// ============================================================================
// SMTC In-Place COM Hooks (DisplayUpdater::Update + SMTC2::UpdateTimelineProperties)
// ============================================================================

using DisplayUpdater_Update_t = HRESULT(STDMETHODCALLTYPE*)(void* pThis);
using Smtc2_UpdateTimeline_t = HRESULT(STDMETHODCALLTYPE*)(void* pThis, void* timelineProps);

DisplayUpdater_Update_t Original_DisplayUpdater_Update = nullptr;
Smtc2_UpdateTimeline_t Original_Smtc2_UpdateTimeline = nullptr;

thread_local bool t_inOurUpdate = false;
std::atomic<int64_t> g_lastDurationMs{0};
std::atomic<uint64_t> g_trackGeneration{0};
std::atomic<int> g_activeWorkers{0};

std::mutex g_stateMutex;
std::wstring g_lastRawKey;
std::wstring g_lastAppliedTitle;
std::wstring g_lastAppliedArtist;

struct ParsedSmtcTrack {
    std::wstring rawTitle;
    std::wstring rawArtist;
    std::wstring rawAlbum;
    std::wstring cleanTitle;
    std::wstring cleanArtist;
    std::wstring cleanAlbum;
    bool hadArtistAlbumDash = false;

    std::wstring CacheKey() const {
        return ToLowerW(cleanTitle) + L"|" + ToLowerW(cleanArtist) + L"|" + ToLowerW(cleanAlbum);
    }
};

ParsedSmtcTrack ParseAppleMusicFields(
    const std::wstring& rawTitle, const std::wstring& rawArtist, const std::wstring& rawAlbum) {
    ParsedSmtcTrack p;
    p.rawTitle = TrimW(rawTitle);
    p.rawArtist = TrimW(rawArtist);
    p.rawAlbum = TrimW(rawAlbum);
    p.cleanTitle = p.rawTitle;
    p.cleanArtist = p.rawArtist;
    p.cleanAlbum = p.rawAlbum;

    const std::wstring emDash = L" \u2014 ";
    auto pos = p.cleanArtist.find(emDash);
    if (pos != std::wstring::npos && pos > 0 && pos + emDash.size() < p.cleanArtist.size()) {
        p.hadArtistAlbumDash = true;
        std::wstring left = TrimW(p.cleanArtist.substr(0, pos));
        std::wstring right = TrimW(p.cleanArtist.substr(pos + emDash.size()));
        p.cleanArtist = left;
        if (p.cleanAlbum.empty()) {
            p.cleanAlbum = right;
        }
    }
    return p;
}

bool IsIdlePlaceholder(const ParsedSmtcTrack& t) {
    if (!t.cleanArtist.empty()) return false;
    return t.cleanTitle.empty() || t.cleanTitle == L"未在播放" ||
           ToLowerW(t.cleanTitle) == L"not playing" || t.cleanTitle == L"再生停止中";
}

bool ReadMusicProps(void* displayUpdater, std::wstring& title, std::wstring& artist, std::wstring& album) {
    using GetMusicPropsFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
    void* musicProps = nullptr;
    if (FAILED(GetVtableMethod<GetMusicPropsFn>(displayUpdater, 12)(displayUpdater, &musicProps)) || !musicProps) {
        return false;
    }

    using GetHStringFn = HRESULT(STDMETHODCALLTYPE*)(void*, HSTRING*);
    ScopedHString hsTitle, hsArtist, hsAlbum;
    if (SUCCEEDED(GetVtableMethod<GetHStringFn>(musicProps, 6)(musicProps, hsTitle.Put()))) {
        title = hsTitle.ToWString();
    }
    if (SUCCEEDED(GetVtableMethod<GetHStringFn>(musicProps, 10)(musicProps, hsArtist.Put()))) {
        artist = hsArtist.ToWString();
    }

    void* musicProps2 = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(musicProps)->QueryInterface(IID_IMusicDisplayProperties2, &musicProps2)) && musicProps2) {
        if (SUCCEEDED(GetVtableMethod<GetHStringFn>(musicProps2, 6)(musicProps2, hsAlbum.Put()))) {
            album = hsAlbum.ToWString();
        }
        reinterpret_cast<IUnknown*>(musicProps2)->Release();
    }

    reinterpret_cast<IUnknown*>(musicProps)->Release();
    return true;
}

bool WriteMusicProps(
    void* displayUpdater,
    const ResolvedAlias& alias,
    const ParsedSmtcTrack& orig,
    const ScopeConfig& cfg) {
    using GetMusicPropsFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
    void* musicProps = nullptr;
    if (FAILED(GetVtableMethod<GetMusicPropsFn>(displayUpdater, 12)(displayUpdater, &musicProps)) || !musicProps) {
        return false;
    }

    std::wstring effTitle = alias.title.empty() ? orig.cleanTitle : alias.title;
    std::wstring effArtist = alias.artist.empty() ? orig.cleanArtist : alias.artist;
    std::wstring effAlbum = alias.album.empty() ? orig.cleanAlbum : alias.album;

    std::wstring outArtist = (cfg.preserveArtistAlbumDash && orig.hadArtistAlbumDash && !effAlbum.empty())
                                 ? (effArtist + L" \u2014 " + effAlbum)
                                 : effArtist;

    using PutHStringFn = HRESULT(STDMETHODCALLTYPE*)(void*, HSTRING);
    ScopedHString hsTitle(effTitle);
    ScopedHString hsArtist(outArtist);
    ScopedHString hsAlbumArtist(effArtist);
    ScopedHString hsAlbum(effAlbum);

    GetVtableMethod<PutHStringFn>(musicProps, 7)(musicProps, hsTitle.Get());
    GetVtableMethod<PutHStringFn>(musicProps, 11)(musicProps, hsArtist.Get());
    GetVtableMethod<PutHStringFn>(musicProps, 9)(musicProps, hsAlbumArtist.Get());

    void* musicProps2 = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(musicProps)->QueryInterface(IID_IMusicDisplayProperties2, &musicProps2)) && musicProps2) {
        if (!effAlbum.empty()) {
            GetVtableMethod<PutHStringFn>(musicProps2, 7)(musicProps2, hsAlbum.Get());
        }
        reinterpret_cast<IUnknown*>(musicProps2)->Release();
    }

    reinterpret_cast<IUnknown*>(musicProps)->Release();

    std::lock_guard<std::mutex> lock(g_stateMutex);
    g_lastAppliedTitle = effTitle;
    g_lastAppliedArtist = outArtist;
    return true;
}

HRESULT STDMETHODCALLTYPE Hooked_Smtc2_UpdateTimeline(void* pThis, void* timelineProps) {
    if (timelineProps) {
        using GetTimeSpanFn = HRESULT(STDMETHODCALLTYPE*)(void*, int64_t*);
        int64_t endTime100ns = 0;
        if (SUCCEEDED(GetVtableMethod<GetTimeSpanFn>(timelineProps, 8)(timelineProps, &endTime100ns)) && endTime100ns > 0) {
            g_lastDurationMs.store(endTime100ns / 10000);
        }
    }
    return Original_Smtc2_UpdateTimeline(pThis, timelineProps);
}

HRESULT STDMETHODCALLTYPE Hooked_DisplayUpdater_Update(void* pThis) {
    if (t_inOurUpdate || g_unloading.load()) {
        return Original_DisplayUpdater_Update(pThis);
    }

    std::wstring rawTitle, rawArtist, rawAlbum;
    if (!ReadMusicProps(pThis, rawTitle, rawArtist, rawAlbum)) {
        return Original_DisplayUpdater_Update(pThis);
    }

    ParsedSmtcTrack parsed = ParseAppleMusicFields(rawTitle, rawArtist, rawAlbum);
    if (IsIdlePlaceholder(parsed)) {
        return Original_DisplayUpdater_Update(pThis);
    }

    // If Apple Music is calling Update() again (e.g. after loading cover art) and MusicProperties
    // still holds our already-applied corrected title/artist, let it pass straight through!
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        if (!g_lastAppliedTitle.empty() &&
            parsed.rawTitle == g_lastAppliedTitle &&
            parsed.rawArtist == g_lastAppliedArtist) {
            return Original_DisplayUpdater_Update(pThis);
        }
    }

    ScopeConfig cfg = GetConfigCopy();
    std::wstring cacheKey = parsed.CacheKey();

    // Fast path: cache hit -> rewrite MusicProperties synchronously BEFORE calling original Update()!
    ResolvedAlias cached;
    if (g_cache.TryGet(cacheKey, cached)) {
        if (IsAliasAcceptable(cached, parsed.cleanTitle, parsed.cleanArtist, cfg)) {
            WriteMusicProps(pThis, cached, parsed, cfg);
            LogDebug(L"[缓存命中] " + parsed.cleanTitle + L" - " + parsed.cleanArtist +
                     L" ==> " + cached.title + L" - " + cached.artist);
            return Original_DisplayUpdater_Update(pThis);
        } else {
            g_cache.Remove(cacheKey);
        }
    }

    // Fast path: negative cache hit -> skip redundant HTTP lookup.
    if (g_cache.IsNegativelyCached(cacheKey)) {
        return Original_DisplayUpdater_Update(pThis);
    }

    // Let original Update() complete immediately so playback, cover art, and timeline never block.
    HRESULT hr = Original_DisplayUpdater_Update(pThis);

    // Avoid spawning duplicate worker for the exact same raw track if Apple Music fires twice rapidly.
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        if (cacheKey == g_lastRawKey) {
            return hr;
        }
        g_lastRawKey = cacheKey;
        g_lastAppliedTitle.clear();
        g_lastAppliedArtist.clear();
        gen = ++g_trackGeneration;
    }

    LogDebug(L"[SMTC] 收到曲目: title=\"" + parsed.cleanTitle + L"\", artist=\"" +
             parsed.cleanArtist + L"\", album=\"" + parsed.cleanAlbum + L"\"");

    reinterpret_cast<IUnknown*>(pThis)->AddRef();
    g_activeWorkers++;

    std::thread([pThis, parsed, cacheKey, gen, cfg]() {
        struct Cleanup {
            void* ptr;
            ~Cleanup() {
                reinterpret_cast<IUnknown*>(ptr)->Release();
                g_activeWorkers--;
            }
        } cleanup{pThis};

        if (g_unloading.load() || gen != g_trackGeneration.load()) return;

        // Brief wait if timeline hasn't arrived yet so durationMs is populated for accurate matching.
        int64_t durMs = g_lastDurationMs.load();
        if (durMs <= 0) {
            Sleep(120);
            durMs = g_lastDurationMs.load();
        }
        if (g_unloading.load() || gen != g_trackGeneration.load()) return;

        auto resolved = ResolveOriginalTrack(parsed.cleanTitle, parsed.cleanArtist, parsed.cleanAlbum, durMs, cfg);
        if (!resolved) {
            // Short 5s cooldown so transient network failures recover quickly, while preventing immediate loops.
            g_cache.PutNegative(cacheKey, /*isTransient=*/true);
            return;
        }
        if (g_unloading.load() || gen != g_trackGeneration.load()) return;

        g_cache.Put(cacheKey, *resolved);
        if (IsAllDigitsAscii(resolved->trackId)) {
            g_cache.Put(L"id:" + Utf8ToWide(resolved->trackId), *resolved);
        }
        g_cache.RememberArtistLang(parsed.cleanArtist, resolved->language);
        g_cache.RememberArtistLang(resolved->artist, resolved->language);
        g_cache.RememberArtistAlias(parsed.cleanArtist, resolved->artist, resolved->language);
        g_cache.RememberAlbumAlias(parsed.cleanAlbum, resolved->album, resolved->language);

        if (resolved->title == parsed.cleanTitle && resolved->artist == parsed.cleanArtist &&
            (resolved->album.empty() || resolved->album == parsed.cleanAlbum)) {
            g_cache.PutNegative(cacheKey, /*isTransient=*/false);
            return;
        }

        // Verify track hasn't changed while resolving, then apply in-place & trigger SMTC Update().
        if (gen == g_trackGeneration.load() && !g_unloading.load()) {
            if (WriteMusicProps(pThis, *resolved, parsed, cfg)) {
                t_inOurUpdate = true;
                Original_DisplayUpdater_Update(pThis);
                t_inOurUpdate = false;
                LogDebug(L"[SMTC 原地修正] " + parsed.cleanTitle + L" - " + parsed.cleanArtist +
                         L" ==> " + resolved->title + L" - " + resolved->artist +
                         L" (" + Utf8ToWide(resolved->language) + L")");
            }
        }
    }).detach();

    return hr;
}

// ============================================================================
// In-App WinRT UI Rewriter (NowPlayingItem + Lockups + Links + Async INPC Refresh)
// ============================================================================

namespace InAppUi {

static const GUID kIidIUnknown = {
    0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}
};
static const GUID IID_IActivationFactory = {
    0x00000035, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}
};
// Microsoft.UI.Xaml.IWindow [61f0ec79-5d52-56b5-86fb-40fa4af288b0]
static const GUID IID_IWindow = {
    0x61f0ec79, 0x5d52, 0x56b5, {0x86, 0xfb, 0x40, 0xfa, 0x4a, 0xf2, 0x88, 0xb0}
};
// Microsoft.UI.Xaml.IFrameworkElement [fe08f13d-dc6a-5495-ad44-c2d8d21863b0]
static const GUID IID_IFrameworkElement = {
    0xfe08f13d, 0xdc6a, 0x5495, {0xad, 0x44, 0xc2, 0xd8, 0xd2, 0x18, 0x63, 0xb0}
};
// Microsoft.UI.Xaml.Data.INotifyPropertyChanged [90b17601-b065-586e-83d9-9adc3a695284]
static const GUID IID_INotifyPropertyChanged = {
    0x90b17601, 0xb065, 0x586e, {0x83, 0xd9, 0x9a, 0xdc, 0x3a, 0x69, 0x52, 0x84}
};
// Microsoft.UI.Xaml.Data.IPropertyChangedEventArgsFactory [7c0c27a8-0b41-5070-b160-fc9ae960a36c]
static const GUID IID_IPropertyChangedEventArgsFactory = {
    0x7c0c27a8, 0x0b41, 0x5070, {0xb1, 0x60, 0xfc, 0x9a, 0xe9, 0x60, 0xa3, 0x6c}
};
// AMP.Services.IPlayerStatics [34d100f9-0f0a-5980-8f04-7af57fdb29b0]
static const GUID IID_IPlayerStatics = {
    0x34d100f9, 0x0f0a, 0x5980, {0x8f, 0x04, 0x7a, 0xf5, 0x7f, 0xdb, 0x29, 0xb0}
};
// AMP.Services.IPlayer [17d33871-0f1a-5864-a0b3-4923c9d4aa79]
static const GUID IID_IPlayer = {
    0x17d33871, 0x0f1a, 0x5864, {0xa0, 0xb3, 0x49, 0x23, 0xc9, 0xd4, 0xaa, 0x79}
};
// AMP.Services.CommonModels.INowPlayingItem [ef795f24-429f-5d31-a8af-d7ce387602f0]
static const GUID IID_INowPlayingItem = {
    0xef795f24, 0x429f, 0x5d31, {0xa8, 0xaf, 0xd7, 0xce, 0x38, 0x76, 0x02, 0xf0}
};
// AMP.Services.CommonModels.ITitledComponent [29691940-53dc-5c20-942f-29eb78f38f1f]
static const GUID IID_ITitledComponent = {
    0x29691940, 0x53dc, 0x5c20, {0x94, 0x2f, 0x29, 0xeb, 0x78, 0xf3, 0x8f, 0x1f}
};
// AMP.Services.CommonModels.ILockup [9fe979c2-14fe-57af-af3a-5a23505f16ff]
static const GUID IID_ILockup = {
    0x9fe979c2, 0x14fe, 0x57af, {0xaf, 0x3a, 0x5a, 0x23, 0x50, 0x5f, 0x16, 0xff}
};
// AMP.Services.CommonModels.ITrackLockup [f455522c-6129-530a-8c00-adb0b031e0f6]
static const GUID IID_ITrackLockup = {
    0xf455522c, 0x6129, 0x530a, {0x8c, 0x00, 0xad, 0xb0, 0xb0, 0x31, 0xe0, 0xf6}
};
// AMP.Services.CommonModels.IPlaylistTrackLockup [363e6975-6243-598c-8523-f57993af361f]
static const GUID IID_IPlaylistTrackLockup = {
    0x363e6975, 0x6243, 0x598c, {0x85, 0x23, 0xf5, 0x79, 0x93, 0xaf, 0x36, 0x1f}
};
// AMP.Services.CommonModels.IAttributedLinkList [7d6a6f62-e45a-5ca8-bf1a-4a1ad4eec1ae]
static const GUID IID_IAttributedLinkList = {
    0x7d6a6f62, 0xe45a, 0x5ca8, {0xbf, 0x1a, 0x4a, 0x1a, 0xd4, 0xee, 0xc1, 0xae}
};
// AMP.Services.CommonModels.ILink [8f0e929b-813f-580f-a383-5e82ec868c9a]
static const GUID IID_ILink = {
    0x8f0e929b, 0x813f, 0x580f, {0xa3, 0x83, 0x5e, 0x82, 0xec, 0x86, 0x8c, 0x9a}
};
// Windows.Foundation.Collections.IVector<AMP.Services.CommonModels.Link> [e6e3ced7-8158-5d1f-a17d-4f9ca9270679]
static const GUID IID_IVector_Link = {
    0xe6e3ced7, 0x8158, 0x5d1f, {0xa1, 0x7d, 0x4f, 0x9c, 0xa9, 0x27, 0x06, 0x79}
};
// Windows.Foundation.Collections.IVectorView<AMP.Services.CommonModels.Link> [f20c6bb4-a897-598d-a388-4ea53d053aec]
static const GUID IID_IVectorView_Link = {
    0xf20c6bb4, 0xa897, 0x598d, {0xa3, 0x88, 0x4e, 0xa5, 0x3d, 0x05, 0x3a, 0xec}
};
// Windows.Foundation.Collections.IObservableVector<AMP.Services.CommonModels.Link> [0d033c39-1e39-5b6a-8fbf-478ccf4bfc8e]
static const GUID IID_IObservableVector_Link = {
    0x0d033c39, 0x1e39, 0x5b6a, {0x8f, 0xbf, 0x47, 0x8c, 0xcf, 0x4b, 0xfc, 0x8e}
};
// Windows.Foundation.Collections.IVectorChangedEventArgs [575933df-34fe-4480-af15-07691f3d5d9b]
static const GUID IID_IVectorChangedEventArgs = {
    0x575933df, 0x34fe, 0x4480, {0xaf, 0x15, 0x07, 0x69, 0x1f, 0x3d, 0x5d, 0x9b}
};
// IInspectable [AF86E2E0-B12D-4c6a-9C5A-D7AA65101E90]
static const GUID kIidIInspectable = {
    0xaf86e2e0, 0xb12d, 0x4c6a, {0x9c, 0x5a, 0xd7, 0xaa, 0x65, 0x10, 0x1e, 0x90}
};

struct ResetVectorChangedEventArgs {
    struct Vtbl {
        HRESULT(STDMETHODCALLTYPE* QueryInterface)(ResetVectorChangedEventArgs*, REFIID, void**);
        ULONG(STDMETHODCALLTYPE* AddRef)(ResetVectorChangedEventArgs*);
        ULONG(STDMETHODCALLTYPE* Release)(ResetVectorChangedEventArgs*);
        HRESULT(STDMETHODCALLTYPE* GetIids)(ResetVectorChangedEventArgs*, ULONG*, IID**);
        HRESULT(STDMETHODCALLTYPE* GetRuntimeClassName)(ResetVectorChangedEventArgs*, HSTRING*);
        HRESULT(STDMETHODCALLTYPE* GetTrustLevel)(ResetVectorChangedEventArgs*, int*);
        HRESULT(STDMETHODCALLTYPE* get_CollectionChange)(ResetVectorChangedEventArgs*, int*);
        HRESULT(STDMETHODCALLTYPE* get_Index)(ResetVectorChangedEventArgs*, uint32_t*);
    };

    const Vtbl* lpVtbl = &kVtbl;
    std::atomic<ULONG> refCount{1};

    static HRESULT STDMETHODCALLTYPE QI(ResetVectorChangedEventArgs* self, REFIID riid, void** ppv) {
        if (!ppv) return E_POINTER;
        if (IsEqualGUID(riid, kIidIUnknown) || IsEqualGUID(riid, kIidIInspectable) ||
            IsEqualGUID(riid, IID_IVectorChangedEventArgs)) {
            *ppv = self;
            AddRefImpl(self);
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    static ULONG STDMETHODCALLTYPE AddRefImpl(ResetVectorChangedEventArgs* self) {
        return self->refCount.fetch_add(1) + 1;
    }
    static ULONG STDMETHODCALLTYPE ReleaseImpl(ResetVectorChangedEventArgs* self) {
        ULONG r = self->refCount.fetch_sub(1) - 1;
        if (r == 0) delete self;
        return r;
    }
    static HRESULT STDMETHODCALLTYPE GetIidsImpl(ResetVectorChangedEventArgs*, ULONG* count, IID** iids) {
        if (count) *count = 0;
        if (iids) *iids = nullptr;
        return S_OK;
    }
    static HRESULT STDMETHODCALLTYPE GetRuntimeClassNameImpl(ResetVectorChangedEventArgs*, HSTRING* name) {
        if (name) *name = nullptr;
        return S_OK;
    }
    static HRESULT STDMETHODCALLTYPE GetTrustLevelImpl(ResetVectorChangedEventArgs*, int* level) {
        if (level) *level = 0;
        return S_OK;
    }
    static HRESULT STDMETHODCALLTYPE GetCollectionChangeImpl(ResetVectorChangedEventArgs*, int* change) {
        if (change) *change = 0; // CollectionChange::Reset
        return S_OK;
    }
    static HRESULT STDMETHODCALLTYPE GetIndexImpl(ResetVectorChangedEventArgs*, uint32_t* index) {
        if (index) *index = 0;
        return S_OK;
    }

    static inline const Vtbl kVtbl = {
        &QI, &AddRefImpl, &ReleaseImpl, &GetIidsImpl,
        &GetRuntimeClassNameImpl, &GetTrustLevelImpl,
        &GetCollectionChangeImpl, &GetIndexImpl
    };
};
// AMP.Services.CommonModels.IArtistDetailHeader [09605c79-fccd-5521-945e-84e7dce72e89]
static const GUID IID_IArtistDetailHeader = {
    0x09605c79, 0xfccd, 0x5521, {0x94, 0x5e, 0x84, 0xe7, 0xdc, 0xe7, 0x2e, 0x89}
};
// AMP.Services.CommonModels.IContentDescriptorDriven [0db3eb30-b156-5201-ac4a-1326648c307b]
static const GUID IID_IContentDescriptorDriven = {
    0x0db3eb30, 0xb156, 0x5201, {0xac, 0x4a, 0x13, 0x26, 0x64, 0x8c, 0x30, 0x7b}
};
// AMP.Services.CommonModels.IContentDescriptor [659506eb-e228-5a4a-b8a4-0af7125fb4e5]
static const GUID IID_IContentDescriptor = {
    0x659506eb, 0xe228, 0x5a4a, {0xb8, 0xa4, 0x0a, 0xf7, 0x12, 0x5f, 0xb4, 0xe5}
};
// AMP.Services.CommonModels.IContentPageViewModel [e23cef91-1308-50a6-a389-9e917b063373]
static const GUID IID_IContentPageViewModel = {
    0xe23cef91, 0x1308, 0x50a6, {0xa3, 0x89, 0x9e, 0x91, 0x7b, 0x06, 0x33, 0x73}
};
// AMP.Services.CommonModels.IPage [5b9cb60b-1f4a-53cf-b616-9d8d5a27c1f9]
static const GUID IID_IPage = {
    0x5b9cb60b, 0x1f4a, 0x53cf, {0xb6, 0x16, 0x9d, 0x8d, 0x5a, 0x27, 0xc1, 0xf9}
};
// AMP.Services.CommonModels.IComponentModelContainer [e4d9e42b-143e-55a0-b149-346a4aa1d6b4]
static const GUID IID_IComponentModelContainer = {
    0xe4d9e42b, 0x143e, 0x55a0, {0xb1, 0x49, 0x34, 0x6a, 0x4a, 0xa1, 0xd6, 0xb4}
};

std::wstring HStringToWide(HSTRING h) {
    if (!h || !g_winrt.WindowsGetStringRawBuffer) return L"";
    UINT32 len = 0;
    PCWSTR buf = g_winrt.WindowsGetStringRawBuffer(h, &len);
    return (buf && len > 0) ? std::wstring(buf, len) : std::wstring();
}

std::wstring ConsumeHString(HSTRING h) {
    std::wstring s = HStringToWide(h);
    if (h && g_winrt.WindowsDeleteString) g_winrt.WindowsDeleteString(h);
    return s;
}

std::wstring GetRuntimeClassName(void* obj) {
    if (!obj) return L"";
    using GetClassNameFn = HRESULT(STDMETHODCALLTYPE*)(void*, HSTRING*);
    HSTRING h = nullptr;
    if (FAILED(GetVtableMethod<GetClassNameFn>(obj, 4)(obj, &h)) || !h) return L"";
    return ConsumeHString(h);
}

std::wstring ShortAmpClassName(const std::wstring& cls) {
    constexpr wchar_t kPrefix[] = L"AMP.Services.CommonModels.";
    if (cls.rfind(kPrefix, 0) == 0) return cls.substr(wcslen(kPrefix));
    return cls;
}

void* GetComIdentity(void* obj) {
    if (!obj) return nullptr;
    IUnknown* unk = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(kIidIUnknown, reinterpret_cast<void**>(&unk))) && unk) {
        void* id = unk;
        unk->Release();
        return id;
    }
    return obj;
}

struct DescriptorInfo {
    std::string adamId;
    bool hasCloud = false;
    bool isAlbum = false;
    bool isArtist = false;
};

std::atomic<bool> g_descProbeLogged{false};

DescriptorInfo ReadDescriptor(void* obj) {
    DescriptorInfo info;
    if (!obj) return info;
    void* driven = nullptr;
    if (FAILED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_IContentDescriptorDriven, &driven)) || !driven) {
        return info;
    }
    using GetObjFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
    void* desc = nullptr;
    if (SUCCEEDED(GetVtableMethod<GetObjFn>(driven, 6)(driven, &desc)) && desc) {
        void* idesc = nullptr;
        if (SUCCEEDED(reinterpret_cast<IUnknown*>(desc)->QueryInterface(IID_IContentDescriptor, &idesc)) && idesc) {
            using GetBoolFn = HRESULT(STDMETHODCALLTYPE*)(void*, uint8_t*);
            using GetHStrFn = HRESULT(STDMETHODCALLTYPE*)(void*, HSTRING*);
            uint8_t hc = 0, ia = 0, iar = 0;
            GetVtableMethod<GetBoolFn>(idesc, 6)(idesc, &hc);
            GetVtableMethod<GetBoolFn>(idesc, 11)(idesc, &ia);
            GetVtableMethod<GetBoolFn>(idesc, 12)(idesc, &iar);
            info.hasCloud = hc != 0;
            info.isAlbum = ia != 0;
            info.isArtist = iar != 0;

            HSTRING hAdam = nullptr;
            if (SUCCEEDED(GetVtableMethod<GetHStrFn>(idesc, 21)(idesc, &hAdam)) && hAdam) {
                info.adamId = WideToUtf8(ConsumeHString(hAdam));
            }
            if (!IsAllDigitsAscii(info.adamId)) {
                std::string canon;
                HSTRING hCanon = nullptr;
                if (SUCCEEDED(GetVtableMethod<GetHStrFn>(idesc, 22)(idesc, &hCanon)) && hCanon) {
                    canon = WideToUtf8(ConsumeHString(hCanon));
                }
                if (IsAllDigitsAscii(canon)) {
                    info.adamId = canon;
                } else if (!info.adamId.empty() || !canon.empty()) {
                    if (!g_descProbeLogged.exchange(true)) {
                        LogDebug(L"[UI][DescProbe] class=" + ShortAmpClassName(GetRuntimeClassName(obj)) +
                                 L" adamId=" + Utf8ToWide(info.adamId) +
                                 L" canonicalId=" + Utf8ToWide(canon) +
                                 L" hasCloud=" + std::to_wstring(info.hasCloud ? 1 : 0));
                    }
                }
            }
            reinterpret_cast<IUnknown*>(idesc)->Release();
        }
        reinterpret_cast<IUnknown*>(desc)->Release();
    }
    reinterpret_cast<IUnknown*>(driven)->Release();
    return info;
}

void* GetAmpServicesFactory(const std::wstring& className) {
    ScopedHString hClass(className);
    void* factory = nullptr;
    if (SUCCEEDED(g_winrt.RoGetActivationFactory(hClass.Get(), IID_IActivationFactory, &factory)) && factory) {
        return factory;
    }
    HMODULE svcMod = GetModuleHandleW(L"AMP.Services.dll");
    if (!svcMod) return nullptr;
    using DllGetActivationFactoryFn = HRESULT(WINAPI*)(HSTRING, void**);
    auto fn = reinterpret_cast<DllGetActivationFactoryFn>(GetProcAddress(svcMod, "DllGetActivationFactory"));
    if (!fn) return nullptr;
    if (SUCCEEDED(fn(hClass.Get(), &factory)) && factory) return factory;
    return nullptr;
}

// ============================================================================
// UI Bridge, INPC Subscriptions & Bounded Async Resolver Pool
// ============================================================================

constexpr UINT WM_APP_NOTIFY_PROP_CHANGED = WM_APP + 101;
constexpr UINT WM_APP_NOTIFY_VEC_CHANGED = WM_APP + 102;
std::atomic<bool> g_uiBootstrapped{false};
HWND g_uiBridgeHwnd = nullptr;
void* g_pceaFactory = nullptr;

struct PropChangedSub {
    int64_t token;
    void* handler; // PropertyChangedEventHandler* or VectorChangedEventHandler* (AddRef'd)
};

std::mutex g_inpcMutex;
std::unordered_map<void*, std::vector<PropChangedSub>> g_inpcSubs;

std::mutex g_vecMutex;
std::unordered_map<void*, std::vector<PropChangedSub>> g_vecSubs;

struct UiNotifyTask {
    void* identity;
    std::vector<std::wstring> propNames;
};
std::mutex g_uiTasksMutex;
std::vector<UiNotifyTask> g_uiTasks;
std::vector<void*> g_vecNotifyTasks;

enum class UiJobKind { SongByAdamId, AlbumByAdamId, SongByText };
struct UiResolveJob {
    UiJobKind kind;
    std::wstring cacheKey;
    std::string adamId;
    std::wstring rawTitle;
    std::wstring rawArtist;
    std::vector<std::wstring> rawArtists;
    std::wstring rawAlbum;
    void* notifyIdentity = nullptr;
    void* notifySubLinksIdentity = nullptr;
    std::vector<std::wstring> notifyProps;
};

std::mutex g_jobMutex;
std::condition_variable g_jobCv;
std::deque<UiResolveJob> g_jobQueue;
std::unordered_set<std::wstring> g_inflightJobs;

enum class HookKind { Getter, PutDataContext, AddPropChanged, RemovePropChanged, AddVecChanged, RemoveVecChanged };
enum class GetterRole { GenericTitle, NowPlayingTitle, NowPlayingSubtitle, NowPlayingArtist, NowPlayingAlbum, LinkTitle, ArtistHeaderTitle };

struct PendingHook {
    void* targetFn;
    std::wstring tag;
    HookKind kind = HookKind::Getter;
    GetterRole role = GetterRole::GenericTitle;
};

std::mutex g_pendingMutex;
std::unordered_set<void*> g_knownHookAddrs;
std::vector<PendingHook> g_pendingHooks;

thread_local bool t_inUiHook = false;

void QueueHook(void* targetFn, const std::wstring& tag, HookKind kind = HookKind::Getter, GetterRole role = GetterRole::GenericTitle) {
    if (!targetFn) return;
    std::lock_guard<std::mutex> lock(g_pendingMutex);
    if (!g_knownHookAddrs.insert(targetFn).second) return;
    g_pendingHooks.push_back({targetFn, tag, kind, role});
}

void PostPropertyChanged(void* identity, std::vector<std::wstring> propNames) {
    if (!identity || !g_uiBridgeHwnd || g_unloading.load()) return;
    {
        std::lock_guard<std::mutex> lock(g_inpcMutex);
        auto it = g_inpcSubs.find(identity);
        if (it == g_inpcSubs.end() || it->second.empty()) return;
    }
    {
        std::lock_guard<std::mutex> lock(g_uiTasksMutex);
        g_uiTasks.push_back({identity, std::move(propNames)});
    }
    PostMessageW(g_uiBridgeHwnd, WM_APP_NOTIFY_PROP_CHANGED, 0, 0);
}

void PostVectorChanged(void* vecIdentity) {
    if (!vecIdentity || !g_uiBridgeHwnd || g_unloading.load()) return;
    {
        std::lock_guard<std::mutex> lock(g_vecMutex);
        auto it = g_vecSubs.find(vecIdentity);
        if (it == g_vecSubs.end() || it->second.empty()) return;
    }
    {
        std::lock_guard<std::mutex> lock(g_uiTasksMutex);
        g_vecNotifyTasks.push_back(vecIdentity);
    }
    PostMessageW(g_uiBridgeHwnd, WM_APP_NOTIFY_VEC_CHANGED, 0, 0);
}

void FirePropertyChangedOnUiThread(void* identity, const std::vector<std::wstring>& propNames) {
    if (!identity || !g_pceaFactory || g_unloading.load()) return;

    std::vector<void*> handlers;
    {
        std::lock_guard<std::mutex> lock(g_inpcMutex);
        auto it = g_inpcSubs.find(identity);
        if (it == g_inpcSubs.end() || it->second.empty()) return;
        for (const auto& sub : it->second) {
            if (sub.handler) {
                reinterpret_cast<IUnknown*>(sub.handler)->AddRef();
                handlers.push_back(sub.handler);
            }
        }
    }
    if (handlers.empty()) return;

    using CreateArgsFn = HRESULT(STDMETHODCALLTYPE*)(void*, HSTRING, void*, void**, void**);
    using InvokeHandlerFn = HRESULT(STDMETHODCALLTYPE*)(void*, void*, void*);

    for (const auto& prop : propNames) {
        ScopedHString hProp(prop);
        void* inner = nullptr;
        void* args = nullptr;
        HRESULT hr = GetVtableMethod<CreateArgsFn>(g_pceaFactory, 6)(
            g_pceaFactory, hProp.Get(), nullptr, &inner, &args);
        if (SUCCEEDED(hr) && args) {
            for (void* h : handlers) {
                GetVtableMethod<InvokeHandlerFn>(h, 3)(h, identity, args);
            }
            reinterpret_cast<IUnknown*>(args)->Release();
        }
        if (inner) reinterpret_cast<IUnknown*>(inner)->Release();
    }

    for (void* h : handlers) {
        reinterpret_cast<IUnknown*>(h)->Release();
    }
}

void FireVectorChangedOnUiThread(void* vecIdentity) {
    if (!vecIdentity || g_unloading.load()) return;

    std::vector<void*> handlers;
    {
        std::lock_guard<std::mutex> lock(g_vecMutex);
        auto it = g_vecSubs.find(vecIdentity);
        if (it == g_vecSubs.end() || it->second.empty()) return;
        for (const auto& sub : it->second) {
            if (sub.handler) {
                reinterpret_cast<IUnknown*>(sub.handler)->AddRef();
                handlers.push_back(sub.handler);
            }
        }
    }
    if (handlers.empty()) return;

    void* obsVec = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(vecIdentity)->QueryInterface(IID_IObservableVector_Link, &obsVec)) && obsVec) {
        auto* args = new ResetVectorChangedEventArgs();
        using InvokeVecHandlerFn = HRESULT(STDMETHODCALLTYPE*)(void*, void*, void*);
        for (void* h : handlers) {
            GetVtableMethod<InvokeVecHandlerFn>(h, 3)(h, obsVec, args);
        }
        ResetVectorChangedEventArgs::ReleaseImpl(args);
        reinterpret_cast<IUnknown*>(obsVec)->Release();
    }

    for (void* h : handlers) {
        reinterpret_cast<IUnknown*>(h)->Release();
    }
}

LRESULT CALLBACK UiBridgeWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_APP_NOTIFY_PROP_CHANGED && !g_unloading.load()) {
        std::vector<UiNotifyTask> tasks;
        {
            std::lock_guard<std::mutex> lock(g_uiTasksMutex);
            tasks.swap(g_uiTasks);
        }
        for (const auto& task : tasks) {
            FirePropertyChangedOnUiThread(task.identity, task.propNames);
        }
        return 0;
    }
    if (msg == WM_APP_NOTIFY_VEC_CHANGED && !g_unloading.load()) {
        std::vector<void*> vecTasks;
        {
            std::lock_guard<std::mutex> lock(g_uiTasksMutex);
            vecTasks.swap(g_vecNotifyTasks);
        }
        for (void* vecId : vecTasks) {
            FireVectorChangedOnUiThread(vecId);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void EnqueueResolveJob(UiResolveJob job, bool highPriority) {
    if (g_unloading.load() || job.cacheKey.empty()) return;
    if (g_cache.IsNegativelyCached(job.cacheKey)) return;
    {
        std::lock_guard<std::mutex> lock(g_jobMutex);
        if (!g_inflightJobs.insert(job.cacheKey).second) return;
        if (g_jobQueue.size() >= 128) {
            g_inflightJobs.erase(g_jobQueue.back().cacheKey);
            g_jobQueue.pop_back();
        }
        if (highPriority) g_jobQueue.push_front(std::move(job));
        else g_jobQueue.push_back(std::move(job));
    }
    g_jobCv.notify_one();
}

void ResolverWorkerLoop() {
    while (!g_unloading.load()) {
        UiResolveJob job;
        {
            std::unique_lock<std::mutex> lock(g_jobMutex);
            g_jobCv.wait(lock, []() { return g_unloading.load() || !g_jobQueue.empty(); });
            if (g_unloading.load()) break;
            job = std::move(g_jobQueue.front());
            g_jobQueue.pop_front();
        }

        ScopeConfig cfg;
        {
            std::lock_guard<std::mutex> lock(g_configMutex);
            cfg = g_config;
        }

        if (cfg.enableInAppUiRewrite && !g_unloading.load()) {
            t_lastSearchRateLimited = false;
            std::optional<ResolvedAlias> resolved;
            if (job.kind == UiJobKind::SongByAdamId) {
                resolved = ResolveSongByAdamId(job.adamId, job.rawTitle, job.rawArtist, job.rawAlbum, cfg);
            } else if (job.kind == UiJobKind::AlbumByAdamId) {
                resolved = ResolveAlbumByAdamId(job.adamId, job.rawTitle, job.rawArtist, cfg);
            } else {
                resolved = ResolveOriginalTrack(job.rawTitle, job.rawArtist, job.rawAlbum, 0, cfg);
            }

            if (resolved) {
                g_cache.Put(job.cacheKey, *resolved);
                if (job.kind != UiJobKind::AlbumByAdamId) {
                    if (!job.rawTitle.empty()) {
                        std::wstring textKey = ToLowerW(TrimW(job.rawTitle)) + L"|" +
                                               ToLowerW(TrimW(job.rawArtist)) + L"|" +
                                               ToLowerW(TrimW(job.rawAlbum));
                        if (textKey != job.cacheKey) g_cache.Put(textKey, *resolved);
                        // Also index under resolved->artist so album-page resolutions (where rawArtist is empty) hit in playlists & SMTC
                        if (job.rawArtist.empty() && !resolved->artist.empty()) {
                            std::wstring resKey = ToLowerW(TrimW(job.rawTitle)) + L"|" +
                                                  ToLowerW(TrimW(resolved->artist)) + L"|";
                            if (resKey != job.cacheKey && resKey != textKey) g_cache.Put(resKey, *resolved);
                        }
                    }
                    if (!job.adamId.empty()) {
                        std::wstring idKey = L"id:" + Utf8ToWide(job.adamId);
                        if (idKey != job.cacheKey) g_cache.Put(idKey, *resolved);
                    }
                }
                bool artistAliasAdded = false;
                if (!job.rawArtists.empty()) {
                    for (const auto& ra : job.rawArtists) {
                        g_cache.RememberArtistLang(ra, resolved->language);
                    }
                    artistAliasAdded = g_cache.RememberArtistAliasesFromList(job.rawArtists, resolved->artist, resolved->language);
                } else if (!job.rawArtist.empty()) {
                    g_cache.RememberArtistLang(job.rawArtist, resolved->language);
                    artistAliasAdded = g_cache.RememberArtistAlias(job.rawArtist, resolved->artist, resolved->language);
                }
                if (!resolved->artist.empty()) {
                    g_cache.RememberArtistLang(resolved->artist, resolved->language);
                }
                if (job.kind == UiJobKind::AlbumByAdamId) {
                    g_cache.RememberAlbumAlias(job.rawTitle, resolved->title, resolved->language);
                } else if (!job.rawAlbum.empty() && !resolved->album.empty()) {
                    g_cache.RememberAlbumAlias(job.rawAlbum, resolved->album, resolved->language);
                }

                bool changed = (resolved->title != job.rawTitle) ||
                               (!job.rawArtist.empty() && !resolved->artist.empty() && resolved->artist != job.rawArtist) ||
                               (!job.rawAlbum.empty() && !resolved->album.empty() && resolved->album != job.rawAlbum) ||
                               artistAliasAdded;
                if (changed) {
                    LogDebug(L"[UI 原地修正] " + job.rawTitle +
                             (job.rawArtist.empty() ? L"" : (L" - " + job.rawArtist)) +
                             L" ==> " + resolved->title +
                             (resolved->artist.empty() ? L"" : (L" - " + resolved->artist)) +
                             L" (" + Utf8ToWide(resolved->language) + L")");
                    if (job.notifyIdentity) {
                        PostPropertyChanged(job.notifyIdentity, job.notifyProps);
                    }
                    if (job.notifySubLinksIdentity) {
                        PostVectorChanged(job.notifySubLinksIdentity);
                    }
                } else {
                    g_cache.PutNegative(job.cacheKey, /*isTransient=*/false);
                }
            } else {
                g_cache.PutNegative(job.cacheKey, /*isTransient=*/t_lastSearchRateLimited);
            }
        }

        {
            std::lock_guard<std::mutex> lock(g_jobMutex);
            g_inflightJobs.erase(job.cacheKey);
        }
    }
}

// ============================================================================
// Helper: Read raw fields from NowPlayingItem or TrackLockup (under t_inUiHook)
// ============================================================================

void ReadNowPlayingRawFields(void* obj, std::wstring& outTitle, std::wstring& outArtist, std::wstring& outAlbum) {
    using GetHStrFn = HRESULT(STDMETHODCALLTYPE*)(void*, HSTRING*);
    void* ititled = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_ITitledComponent, &ititled)) && ititled) {
        HSTRING h = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetHStrFn>(ititled, 6)(ititled, &h)) && h) outTitle = ConsumeHString(h);
        reinterpret_cast<IUnknown*>(ititled)->Release();
    }
    void* inp = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_INowPlayingItem, &inp)) && inp) {
        HSTRING hArt = nullptr, hAlb = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetHStrFn>(inp, 7)(inp, &hArt)) && hArt) outArtist = ConsumeHString(hArt);
        if (SUCCEEDED(GetVtableMethod<GetHStrFn>(inp, 8)(inp, &hAlb)) && hAlb) outAlbum = ConsumeHString(hAlb);
        reinterpret_cast<IUnknown*>(inp)->Release();
    }
}

void ReadAllLinkTitlesFromCollection(void* maybeListOrVec, int depth, std::vector<std::wstring>& outTitles) {
    if (!maybeListOrVec || depth > 3 || outTitles.size() >= 8) return;
    void* ilink = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(maybeListOrVec)->QueryInterface(IID_ILink, &ilink)) && ilink) {
        using GetHStrFn = HRESULT(STDMETHODCALLTYPE*)(void*, HSTRING*);
        HSTRING h = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetHStrFn>(ilink, 8)(ilink, &h)) && h) {
            std::wstring s = TrimW(ConsumeHString(h));
            if (!s.empty() && !TrackCache::IsMetadataSubtitleNotArtist(s)) {
                outTitles.push_back(std::move(s));
            }
        }
        reinterpret_cast<IUnknown*>(ilink)->Release();
        return;
    }

    void* attrList = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(maybeListOrVec)->QueryInterface(IID_IAttributedLinkList, &attrList)) && attrList) {
        using GetObjFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
        void* linksVec = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetObjFn>(attrList, 6)(attrList, &linksVec)) && linksVec) {
            ReadAllLinkTitlesFromCollection(linksVec, depth + 1, outTitles);
            reinterpret_cast<IUnknown*>(linksVec)->Release();
        }
        reinterpret_cast<IUnknown*>(attrList)->Release();
        return;
    }

    // IObservableVector<Link> only has add/remove_VectorChanged at slots 6/7; QI IVector<Link> / IVectorView<Link> for GetAt/get_Size!
    void* vec = nullptr;
    bool ownedVec = false;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(maybeListOrVec)->QueryInterface(IID_IVector_Link, &vec)) && vec) {
        ownedVec = true;
    } else if (SUCCEEDED(reinterpret_cast<IUnknown*>(maybeListOrVec)->QueryInterface(IID_IVectorView_Link, &vec)) && vec) {
        ownedVec = true;
    } else {
        vec = maybeListOrVec;
    }

    using GetSizeFn = HRESULT(STDMETHODCALLTYPE*)(void*, uint32_t*);
    using GetAtFn = HRESULT(STDMETHODCALLTYPE*)(void*, uint32_t, void**);
    uint32_t count = 0;
    if (SUCCEEDED(GetVtableMethod<GetSizeFn>(vec, 7)(vec, &count)) && count > 0) {
        uint32_t limit = count > 8 ? 8 : count;
        for (uint32_t i = 0; i < limit && outTitles.size() < 8; ++i) {
            void* elem = nullptr;
            if (SUCCEEDED(GetVtableMethod<GetAtFn>(vec, 6)(vec, i, &elem)) && elem) {
                ReadAllLinkTitlesFromCollection(elem, depth + 1, outTitles);
                reinterpret_cast<IUnknown*>(elem)->Release();
            }
        }
    }
    if (ownedVec) reinterpret_cast<IUnknown*>(vec)->Release();
}

std::vector<std::wstring> ReadLockupAllArtists(void* obj, void** outSubLinksIdentity = nullptr) {
    if (outSubLinksIdentity) *outSubLinksIdentity = nullptr;
    std::vector<std::wstring> artists;
    void* ilockup = nullptr;
    if (FAILED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_ILockup, &ilockup)) || !ilockup) return artists;
    using GetObjFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
    void* subLinks = nullptr;
    if (SUCCEEDED(GetVtableMethod<GetObjFn>(ilockup, 10)(ilockup, &subLinks)) && subLinks) {
        if (outSubLinksIdentity) {
            void* obsVec = nullptr;
            if (SUCCEEDED(reinterpret_cast<IUnknown*>(subLinks)->QueryInterface(IID_IObservableVector_Link, &obsVec)) && obsVec) {
                *outSubLinksIdentity = GetComIdentity(obsVec);
                reinterpret_cast<IUnknown*>(obsVec)->Release();
            }
        }
        ReadAllLinkTitlesFromCollection(subLinks, 0, artists);
        reinterpret_cast<IUnknown*>(subLinks)->Release();
    }
    reinterpret_cast<IUnknown*>(ilockup)->Release();
    return artists;
}

std::wstring JoinArtistList(const std::vector<std::wstring>& artists) {
    std::wstring joined;
    for (size_t i = 0; i < artists.size(); ++i) {
        if (i > 0) joined += L" & ";
        joined += artists[i];
    }
    return joined;
}

// ============================================================================
// Object Discovery (recursively unwraps IAttributedLinkList & Containers)
// ============================================================================

void DiscoverObjectGetters(void* obj, int depth);

std::atomic<bool> g_linkHookFound{false};
std::atomic<bool> g_linkProbeLogged{false};

void DiscoverLinkCollection(void* maybeListOrVec, int depth) {
    if (!maybeListOrVec || depth > 4) return;

    void* ilink = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(maybeListOrVec)->QueryInterface(IID_ILink, &ilink)) && ilink) {
        g_linkHookFound.store(true);
        QueueHook(GetVtableMethod<void*>(ilink, 8), L"Link::Title", HookKind::Getter, GetterRole::LinkTitle);
        reinterpret_cast<IUnknown*>(ilink)->Release();
        return;
    }

    // Hook IObservableVector<Link>::VectorChanged for live artist-column refresh
    void* obsVec = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(maybeListOrVec)->QueryInterface(IID_IObservableVector_Link, &obsVec)) && obsVec) {
        QueueHook(GetVtableMethod<void*>(obsVec, 6), L"IObservableVector<Link>::add_VectorChanged", HookKind::AddVecChanged);
        QueueHook(GetVtableMethod<void*>(obsVec, 7), L"IObservableVector<Link>::remove_VectorChanged", HookKind::RemoveVecChanged);
        reinterpret_cast<IUnknown*>(obsVec)->Release();
    }

    void* attrList = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(maybeListOrVec)->QueryInterface(IID_IAttributedLinkList, &attrList)) && attrList) {
        using GetObjFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
        void* linksVec = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetObjFn>(attrList, 6)(attrList, &linksVec)) && linksVec) {
            DiscoverLinkCollection(linksVec, depth + 1);
            reinterpret_cast<IUnknown*>(linksVec)->Release();
        }
        reinterpret_cast<IUnknown*>(attrList)->Release();
        return;
    }

    void* vec = nullptr;
    bool ownedVec = false;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(maybeListOrVec)->QueryInterface(IID_IVector_Link, &vec)) && vec) {
        ownedVec = true;
    } else if (SUCCEEDED(reinterpret_cast<IUnknown*>(maybeListOrVec)->QueryInterface(IID_IVectorView_Link, &vec)) && vec) {
        ownedVec = true;
    } else {
        vec = maybeListOrVec;
    }

    using GetSizeFn = HRESULT(STDMETHODCALLTYPE*)(void*, uint32_t*);
    using GetAtFn = HRESULT(STDMETHODCALLTYPE*)(void*, uint32_t, void**);
    uint32_t count = 0;
    HRESULT hrSize = GetVtableMethod<GetSizeFn>(vec, 7)(vec, &count);
    if (SUCCEEDED(hrSize) && count > 0) {
        uint32_t limit = count > 4 ? 4 : count;
        for (uint32_t i = 0; i < limit; ++i) {
            void* elem = nullptr;
            if (SUCCEEDED(GetVtableMethod<GetAtFn>(vec, 6)(vec, i, &elem)) && elem) {
                DiscoverLinkCollection(elem, depth + 1);
                reinterpret_cast<IUnknown*>(elem)->Release();
            }
        }
    } else if (!g_linkProbeLogged.exchange(true)) {
        LogDebug(L"[UI][LinkProbe] collection class=" + GetRuntimeClassName(maybeListOrVec) +
                 L" ownedVec=" + std::to_wstring(ownedVec ? 1 : 0) +
                 L" count=" + std::to_wstring(count));
    }
    if (ownedVec) reinterpret_cast<IUnknown*>(vec)->Release();
}

void DiscoverLockupLinks(void* obj) {
    if (!obj) return;
    using GetObjFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);

    void* ilockup = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_ILockup, &ilockup)) && ilockup) {
        void* subLinks = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetObjFn>(ilockup, 10)(ilockup, &subLinks)) && subLinks) {
            DiscoverLinkCollection(subLinks, 0);
            reinterpret_cast<IUnknown*>(subLinks)->Release();
        }
        reinterpret_cast<IUnknown*>(ilockup)->Release();
    }

    void* itrack = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_ITrackLockup, &itrack)) && itrack) {
        void* tertLinks = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetObjFn>(itrack, 17)(itrack, &tertLinks)) && tertLinks) {
            DiscoverLinkCollection(tertLinks, 0);
            reinterpret_cast<IUnknown*>(tertLinks)->Release();
        }
        reinterpret_cast<IUnknown*>(itrack)->Release();
    }

    void* iplTrack = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_IPlaylistTrackLockup, &iplTrack)) && iplTrack) {
        void* tertLinks = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetObjFn>(iplTrack, 12)(iplTrack, &tertLinks)) && tertLinks) {
            DiscoverLinkCollection(tertLinks, 0);
            reinterpret_cast<IUnknown*>(tertLinks)->Release();
        }
        reinterpret_cast<IUnknown*>(iplTrack)->Release();
    }
}

void DiscoverObjectGetters(void* obj, int depth) {
    if (!obj || depth > 3) return;

    std::wstring cls = GetRuntimeClassName(obj);
    if (cls.rfind(L"AMP.Services.", 0) != 0) return;
    std::wstring shortCls = ShortAmpClassName(cls);

    // Unwrap AttributedLinkList directly if encountered
    void* attrList = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_IAttributedLinkList, &attrList)) && attrList) {
        DiscoverLinkCollection(obj, depth + 1);
        reinterpret_cast<IUnknown*>(attrList)->Release();
        return;
    }

    bool skipTitleHook =
        shortCls.find(L"Footer") != std::wstring::npos ||
        shortCls.find(L"Button") != std::wstring::npos ||
        shortCls.find(L"MenuItem") != std::wstring::npos ||
        shortCls.find(L"Sidebar") != std::wstring::npos ||
        shortCls.find(L"EmptyState") != std::wstring::npos ||
        shortCls.find(L"ContainerDetailHeaderLockup") != std::wstring::npos;

    if (!skipTitleHook) {
        void* ititled = nullptr;
        if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_ITitledComponent, &ititled)) && ititled) {
            QueueHook(GetVtableMethod<void*>(ititled, 6), shortCls + L"::Title", HookKind::Getter, GetterRole::GenericTitle);
            reinterpret_cast<IUnknown*>(ititled)->Release();
        }
        void* iartistHdr = nullptr;
        if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_IArtistDetailHeader, &iartistHdr)) && iartistHdr) {
            QueueHook(GetVtableMethod<void*>(iartistHdr, 6), shortCls + L"::ArtistHeaderTitle", HookKind::Getter, GetterRole::ArtistHeaderTitle);
            reinterpret_cast<IUnknown*>(iartistHdr)->Release();
        }
        void* ilink = nullptr;
        if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_ILink, &ilink)) && ilink) {
            QueueHook(GetVtableMethod<void*>(ilink, 8), shortCls + L"::LinkTitle", HookKind::Getter, GetterRole::LinkTitle);
            reinterpret_cast<IUnknown*>(ilink)->Release();
        }
        // Hook INotifyPropertyChanged on media Lockups for live async refresh
        if (shortCls.find(L"TrackLockup") != std::wstring::npos ||
            shortCls.find(L"AlbumDetailHeaderLockup") != std::wstring::npos ||
            shortCls.find(L"SquareLockup") != std::wstring::npos) {
            void* inpc = nullptr;
            if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_INotifyPropertyChanged, &inpc)) && inpc) {
                QueueHook(GetVtableMethod<void*>(inpc, 6), shortCls + L"::add_PropChanged", HookKind::AddPropChanged);
                QueueHook(GetVtableMethod<void*>(inpc, 7), shortCls + L"::remove_PropChanged", HookKind::RemovePropChanged);
                reinterpret_cast<IUnknown*>(inpc)->Release();
            }
        }
    }

    using GetObjFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);

    void* ilockup = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_ILockup, &ilockup)) && ilockup) {
        void* subLinks = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetObjFn>(ilockup, 10)(ilockup, &subLinks)) && subLinks) {
            DiscoverLinkCollection(subLinks, depth + 1);
            reinterpret_cast<IUnknown*>(subLinks)->Release();
        }
        reinterpret_cast<IUnknown*>(ilockup)->Release();
    }

    void* itrack = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_ITrackLockup, &itrack)) && itrack) {
        void* tertLinks = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetObjFn>(itrack, 17)(itrack, &tertLinks)) && tertLinks) {
            DiscoverLinkCollection(tertLinks, depth + 1);
            reinterpret_cast<IUnknown*>(tertLinks)->Release();
        }
        reinterpret_cast<IUnknown*>(itrack)->Release();
    }

    void* iplTrack = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_IPlaylistTrackLockup, &iplTrack)) && iplTrack) {
        void* tertLinks = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetObjFn>(iplTrack, 12)(iplTrack, &tertLinks)) && tertLinks) {
            DiscoverLinkCollection(tertLinks, depth + 1);
            reinterpret_cast<IUnknown*>(tertLinks)->Release();
        }
        reinterpret_cast<IUnknown*>(iplTrack)->Release();
    }

    void* icontainer = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_IComponentModelContainer, &icontainer)) && icontainer) {
        void* itemsVec = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetObjFn>(icontainer, 6)(icontainer, &itemsVec)) && itemsVec) {
            using GetSizeFn = HRESULT(STDMETHODCALLTYPE*)(void*, uint32_t*);
            using GetAtFn = HRESULT(STDMETHODCALLTYPE*)(void*, uint32_t, void**);
            uint32_t count = 0;
            if (SUCCEEDED(GetVtableMethod<GetSizeFn>(itemsVec, 7)(itemsVec, &count)) && count > 0) {
                uint32_t limit = count > 4 ? 4 : count;
                for (uint32_t i = 0; i < limit; ++i) {
                    void* itemObj = nullptr;
                    if (SUCCEEDED(GetVtableMethod<GetAtFn>(itemsVec, 6)(itemsVec, i, &itemObj)) && itemObj) {
                        DiscoverObjectGetters(itemObj, depth + 1);
                        reinterpret_cast<IUnknown*>(itemObj)->Release();
                    }
                }
            }
            reinterpret_cast<IUnknown*>(itemsVec)->Release();
        }
        reinterpret_cast<IUnknown*>(icontainer)->Release();
    }

    void* icontentVm = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(obj)->QueryInterface(IID_IContentPageViewModel, &icontentVm)) && icontentVm) {
        void* pageObj = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetObjFn>(icontentVm, 18)(icontentVm, &pageObj)) && pageObj) {
            void* ipage = nullptr;
            if (SUCCEEDED(reinterpret_cast<IUnknown*>(pageObj)->QueryInterface(IID_IPage, &ipage)) && ipage) {
                void* hdr = nullptr;
                if (SUCCEEDED(GetVtableMethod<GetObjFn>(ipage, 10)(ipage, &hdr)) && hdr) {
                    DiscoverObjectGetters(hdr, depth + 1);
                    reinterpret_cast<IUnknown*>(hdr)->Release();
                }
                void* secVec = nullptr;
                if (SUCCEEDED(GetVtableMethod<GetObjFn>(ipage, 15)(ipage, &secVec)) && secVec) {
                    using GetSizeFn = HRESULT(STDMETHODCALLTYPE*)(void*, uint32_t*);
                    using GetAtFn = HRESULT(STDMETHODCALLTYPE*)(void*, uint32_t, void**);
                    uint32_t count = 0;
                    if (SUCCEEDED(GetVtableMethod<GetSizeFn>(secVec, 7)(secVec, &count)) && count > 0) {
                        uint32_t limit = count > 8 ? 8 : count;
                        for (uint32_t i = 0; i < limit; ++i) {
                            void* secObj = nullptr;
                            if (SUCCEEDED(GetVtableMethod<GetAtFn>(secVec, 6)(secVec, i, &secObj)) && secObj) {
                                DiscoverObjectGetters(secObj, depth + 1);
                                reinterpret_cast<IUnknown*>(secObj)->Release();
                            }
                        }
                    }
                    reinterpret_cast<IUnknown*>(secVec)->Release();
                }
                reinterpret_cast<IUnknown*>(ipage)->Release();
            }
            reinterpret_cast<IUnknown*>(pageObj)->Release();
        }
        reinterpret_cast<IUnknown*>(icontentVm)->Release();
    }
}

void BootstrapMainWindowOnUiThread() {
    if (g_uiBootstrapped.exchange(true)) return;

    g_uiBridgeHwnd = CreateWindowExW(
        0, L"STATIC", L"TitleScopeUiBridge", 0, 0, 0, 0, 0,
        HWND_MESSAGE, nullptr, nullptr, nullptr);
    if (g_uiBridgeHwnd) {
        SetWindowLongPtrW(g_uiBridgeHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(UiBridgeWndProc));
    }

    ScopedHString pceaClass(L"Microsoft.UI.Xaml.Data.PropertyChangedEventArgs");
    g_winrt.RoGetActivationFactory(pceaClass.Get(), IID_IPropertyChangedEventArgsFactory, &g_pceaFactory);

    HMODULE utils = GetModuleHandleW(L"AMP.Utils.dll");
    if (!utils) return;
    constexpr char exportName[] =
        "?GetAppProperty@SharedUtils@@YA?AUIInspectable@Foundation@Windows@winrt@@AEBUhstring@5@@Z";
    using GetAppPropertyAbiFn = void**(__cdecl*)(void** outInspectable, const HSTRING* propName);
    auto fn = reinterpret_cast<GetAppPropertyAbiFn>(GetProcAddress(utils, exportName));
    if (!fn) return;

    ScopedHString propMainWindow(L"MainWindow");
    HSTRING hName = propMainWindow.Get();
    void* winObj = nullptr;
    fn(&winObj, &hName);
    if (!winObj) return;

    void* iwin = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(winObj)->QueryInterface(IID_IWindow, &iwin)) && iwin) {
        using GetObjFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
        void* contentObj = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetObjFn>(iwin, 8)(iwin, &contentObj)) && contentObj) {
            void* ife = nullptr;
            if (SUCCEEDED(reinterpret_cast<IUnknown*>(contentObj)->QueryInterface(IID_IFrameworkElement, &ife)) && ife) {
                QueueHook(GetVtableMethod<void*>(ife, 37), L"IFrameworkElement::put_DataContext", HookKind::PutDataContext);
                void* dcObj = nullptr;
                if (SUCCEEDED(GetVtableMethod<GetObjFn>(ife, 36)(ife, &dcObj)) && dcObj) {
                    DiscoverObjectGetters(dcObj, 0);
                    reinterpret_cast<IUnknown*>(dcObj)->Release();
                }
                reinterpret_cast<IUnknown*>(ife)->Release();
            }
            reinterpret_cast<IUnknown*>(contentObj)->Release();
        }
        reinterpret_cast<IUnknown*>(iwin)->Release();
    }
    reinterpret_cast<IUnknown*>(winObj)->Release();
    LogDebug(L"[UI] 已完成 MainWindow 与消息桥初始化");
}

// ============================================================================
// Hook Implementations: put_DataContext, INPC (8 slots), Getters (48 slots)
// ============================================================================

using PutDataContextFn = HRESULT(STDMETHODCALLTYPE*)(void* pThis, void* value);
PutDataContextFn Orig_PutDataContext = nullptr;

HRESULT STDMETHODCALLTYPE Hook_PutDataContext(void* pThis, void* value) {
    if (value && !t_inUiHook && !g_unloading.load()) {
        t_inUiHook = true;
        DiscoverObjectGetters(value, 0);
        t_inUiHook = false;
    }
    return Orig_PutDataContext(pThis, value);
}

using AddPropChangedFn = HRESULT(STDMETHODCALLTYPE*)(void* pThis, void* handler, int64_t* token);
using RemovePropChangedFn = HRESULT(STDMETHODCALLTYPE*)(void* pThis, int64_t token);

constexpr int kMaxInpcHooks = 12;
AddPropChangedFn g_addInpcOrig[kMaxInpcHooks] = {};
RemovePropChangedFn g_remInpcOrig[kMaxInpcHooks] = {};
std::atomic<int> g_addInpcCount{0};
std::atomic<int> g_remInpcCount{0};

HRESULT HandleAddPropChanged(int idx, void* pThis, void* handler, int64_t* token) {
    HRESULT hr = g_addInpcOrig[idx](pThis, handler, token);
    if (SUCCEEDED(hr) && handler && token && !g_unloading.load()) {
        void* identity = GetComIdentity(pThis);
        reinterpret_cast<IUnknown*>(handler)->AddRef();
        std::lock_guard<std::mutex> lock(g_inpcMutex);
        g_inpcSubs[identity].push_back({*token, handler});
    }
    return hr;
}

HRESULT HandleRemovePropChanged(int idx, void* pThis, int64_t token) {
    void* toRelease = nullptr;
    {
        void* identity = GetComIdentity(pThis);
        std::lock_guard<std::mutex> lock(g_inpcMutex);
        auto it = g_inpcSubs.find(identity);
        if (it != g_inpcSubs.end()) {
            auto& vec = it->second;
            for (auto vit = vec.begin(); vit != vec.end(); ++vit) {
                if (vit->token == token) {
                    toRelease = vit->handler;
                    vec.erase(vit);
                    break;
                }
            }
            if (vec.empty()) g_inpcSubs.erase(it);
        }
    }
    if (toRelease) reinterpret_cast<IUnknown*>(toRelease)->Release();
    return g_remInpcOrig[idx](pThis, token);
}

template <int N> HRESULT STDMETHODCALLTYPE AddInpcThunk(void* p, void* h, int64_t* t) { return HandleAddPropChanged(N, p, h, t); }
template <int N> HRESULT STDMETHODCALLTYPE RemInpcThunk(void* p, int64_t t) { return HandleRemovePropChanged(N, p, t); }

static const AddPropChangedFn kAddInpcThunks[kMaxInpcHooks] = {
    &AddInpcThunk<0>, &AddInpcThunk<1>, &AddInpcThunk<2>, &AddInpcThunk<3>,
    &AddInpcThunk<4>, &AddInpcThunk<5>, &AddInpcThunk<6>, &AddInpcThunk<7>,
    &AddInpcThunk<8>, &AddInpcThunk<9>, &AddInpcThunk<10>, &AddInpcThunk<11>,
};
static const RemovePropChangedFn kRemInpcThunks[kMaxInpcHooks] = {
    &RemInpcThunk<0>, &RemInpcThunk<1>, &RemInpcThunk<2>, &RemInpcThunk<3>,
    &RemInpcThunk<4>, &RemInpcThunk<5>, &RemInpcThunk<6>, &RemInpcThunk<7>,
    &RemInpcThunk<8>, &RemInpcThunk<9>, &RemInpcThunk<10>, &RemInpcThunk<11>,
};

constexpr int kMaxVecHooks = 4;
AddPropChangedFn g_addVecOrig[kMaxVecHooks] = {};
RemovePropChangedFn g_remVecOrig[kMaxVecHooks] = {};
std::atomic<int> g_addVecCount{0};
std::atomic<int> g_remVecCount{0};

HRESULT HandleAddVecChanged(int idx, void* pThis, void* handler, int64_t* token) {
    HRESULT hr = g_addVecOrig[idx](pThis, handler, token);
    if (SUCCEEDED(hr) && handler && token && !g_unloading.load()) {
        void* identity = GetComIdentity(pThis);
        reinterpret_cast<IUnknown*>(handler)->AddRef();
        std::lock_guard<std::mutex> lock(g_vecMutex);
        g_vecSubs[identity].push_back({*token, handler});
    }
    return hr;
}

HRESULT HandleRemoveVecChanged(int idx, void* pThis, int64_t token) {
    void* toRelease = nullptr;
    {
        void* identity = GetComIdentity(pThis);
        std::lock_guard<std::mutex> lock(g_vecMutex);
        auto it = g_vecSubs.find(identity);
        if (it != g_vecSubs.end()) {
            auto& vec = it->second;
            for (auto vit = vec.begin(); vit != vec.end(); ++vit) {
                if (vit->token == token) {
                    toRelease = vit->handler;
                    vec.erase(vit);
                    break;
                }
            }
            if (vec.empty()) g_vecSubs.erase(it);
        }
    }
    if (toRelease) reinterpret_cast<IUnknown*>(toRelease)->Release();
    return g_remVecOrig[idx](pThis, token);
}

template <int N> HRESULT STDMETHODCALLTYPE AddVecThunk(void* p, void* h, int64_t* t) { return HandleAddVecChanged(N, p, h, t); }
template <int N> HRESULT STDMETHODCALLTYPE RemVecThunk(void* p, int64_t t) { return HandleRemoveVecChanged(N, p, t); }

static const AddPropChangedFn kAddVecThunks[kMaxVecHooks] = {
    &AddVecThunk<0>, &AddVecThunk<1>, &AddVecThunk<2>, &AddVecThunk<3>,
};
static const RemovePropChangedFn kRemVecThunks[kMaxVecHooks] = {
    &RemVecThunk<0>, &RemVecThunk<1>, &RemVecThunk<2>, &RemVecThunk<3>,
};

using GetHStringFn = HRESULT(STDMETHODCALLTYPE*)(void* pThis, HSTRING* value);
constexpr int kMaxDynHooks = 48;
GetHStringFn g_dynOrig[kMaxDynHooks] = {};
GetterRole g_dynRole[kMaxDynHooks] = {};
std::atomic<int> g_dynCount{0};

bool ReplaceHString(HSTRING* outVal, const std::wstring& newText) {
    if (!outVal || newText.empty() || !g_winrt.WindowsCreateString) return false;
    HSTRING newH = nullptr;
    if (SUCCEEDED(g_winrt.WindowsCreateString(newText.c_str(), static_cast<UINT32>(newText.size()), &newH)) && newH) {
        if (*outVal && g_winrt.WindowsDeleteString) g_winrt.WindowsDeleteString(*outVal);
        *outVal = newH;
        return true;
    }
    return false;
}

std::wstring FormatSubtitle(const std::wstring& origSubtitle, const std::wstring& newArtist, const std::wstring& newAlbum) {
    size_t dashPos = origSubtitle.find(L" \x2014 ");
    if (dashPos != std::wstring::npos) {
        std::wstring origArt = origSubtitle.substr(0, dashPos);
        std::wstring origAlb = origSubtitle.substr(dashPos + 3);
        std::wstring art = newArtist.empty() ? origArt : newArtist;
        std::wstring alb = newAlbum.empty() ? origAlb : newAlbum;
        return art + L" \x2014 " + alb;
    }
    return newArtist.empty() ? origSubtitle : newArtist;
}

HRESULT HandleGetterHook(int slotIdx, void* pThis, HSTRING* outVal) {
    GetHStringFn origFn = g_dynOrig[slotIdx];
    if (!origFn) return E_FAIL;
    HRESULT hr = origFn(pThis, outVal);
    if (FAILED(hr) || !outVal || !*outVal || t_inUiHook || g_unloading.load()) {
        return hr;
    }

    ScopeConfig cfg;
    {
        std::lock_guard<std::mutex> lock(g_configMutex);
        cfg = g_config;
    }
    if (!cfg.enableInAppUiRewrite) return hr;

    t_inUiHook = true;

    if (!g_uiBootstrapped.load()) {
        BootstrapMainWindowOnUiThread();
    }

    std::wstring cls = GetRuntimeClassName(pThis);
    std::wstring shortCls = ShortAmpClassName(cls);
    std::wstring origText = HStringToWide(*outVal);

    if (!origText.empty() && origText != L"正在连接…" && origText != L"Connecting…") {
        GetterRole role = g_dynRole[slotIdx];

        if (shortCls == L"NowPlayingItem") {
            DescriptorInfo desc = ReadDescriptor(pThis);
            std::wstring rawTitle, rawArtist, rawAlbum;
            ReadNowPlayingRawFields(pThis, rawTitle, rawArtist, rawAlbum);

            ResolvedAlias cached;
            bool hit = false;
            std::wstring idKey = IsAllDigitsAscii(desc.adamId) ? (L"id:" + Utf8ToWide(desc.adamId)) : L"";
            if (!idKey.empty() && g_cache.TryGet(idKey, cached)) {
                hit = true;
            } else if (!rawTitle.empty() && g_cache.TryGetByTitleArtist(rawTitle, rawArtist, cached)) {
                hit = true;
            }

            if (hit && cfg.IsAliasAllowed(cached.language, cached.title, cached.artist)) {
                if (role == GetterRole::NowPlayingTitle || role == GetterRole::GenericTitle) {
                    if (!cached.title.empty() && cached.title != origText) ReplaceHString(outVal, cached.title);
                } else if (role == GetterRole::NowPlayingArtist) {
                    if (!cached.artist.empty() && cached.artist != origText) ReplaceHString(outVal, cached.artist);
                } else if (role == GetterRole::NowPlayingAlbum) {
                    if (!cached.album.empty() && cached.album != origText) ReplaceHString(outVal, cached.album);
                } else if (role == GetterRole::NowPlayingSubtitle) {
                    std::wstring sub = FormatSubtitle(origText, cached.artist, cached.album);
                    if (sub != origText) ReplaceHString(outVal, sub);
                }
                {
                    std::lock_guard<std::mutex> lock(g_stateMutex);
                    if (!cached.title.empty()) g_lastAppliedTitle = cached.title;
                    if (!cached.artist.empty()) g_lastAppliedArtist = cached.artist;
                }
            } else if (!rawTitle.empty()) {
                UiResolveJob job;
                if (IsAllDigitsAscii(desc.adamId)) {
                    job.kind = UiJobKind::SongByAdamId;
                    job.cacheKey = idKey;
                    job.adamId = desc.adamId;
                } else {
                    job.kind = UiJobKind::SongByText;
                    job.cacheKey = ToLowerW(TrimW(rawTitle)) + L"|" + ToLowerW(TrimW(rawArtist)) + L"|" + ToLowerW(TrimW(rawAlbum));
                }
                job.rawTitle = rawTitle;
                job.rawArtist = rawArtist;
                job.rawAlbum = rawAlbum;
                job.notifyIdentity = GetComIdentity(pThis);
                job.notifyProps = {L"Title", L"Subtitle", L"Name", L"Artist", L"Album"};
                EnqueueResolveJob(std::move(job), /*highPriority=*/true);
            }
        } else if (shortCls == L"Link" || shortCls == L"LinkComponentModel" ||
                   shortCls == L"ArtistDetailHeader" || shortCls == L"ArtistDetailHeaderLockup" ||
                   shortCls == L"CircleLockup") {
            std::wstring resolved;
            std::string lang;
            if (g_cache.TryGetArtistAlias(origText, resolved, lang) && cfg.IsLanguageAllowed(lang)) {
                if (resolved != origText) ReplaceHString(outVal, resolved);
            } else if ((shortCls == L"Link" || shortCls == L"LinkComponentModel") &&
                       g_cache.TryGetAlbumAlias(origText, resolved, lang) && cfg.IsLanguageAllowed(lang)) {
                if (resolved != origText) ReplaceHString(outVal, resolved);
            }
        } else if (shortCls == L"AlbumTrackLockup" || shortCls == L"PlaylistTrackLockup" || shortCls == L"TrackLockup") {
            if (!g_linkHookFound.load()) {
                DiscoverLockupLinks(pThis);
            }
            DescriptorInfo desc = ReadDescriptor(pThis);
            ResolvedAlias cached;
            bool hit = false;
            std::wstring idKey = IsAllDigitsAscii(desc.adamId) ? (L"id:" + Utf8ToWide(desc.adamId)) : L"";
            void* subLinksId = nullptr;
            std::vector<std::wstring> rawArtists = ReadLockupAllArtists(pThis, &subLinksId);
            std::wstring rawArtist = JoinArtistList(rawArtists);

            if (!idKey.empty() && g_cache.TryGet(idKey, cached)) {
                hit = true;
            } else if (g_cache.TryGetByTitleArtist(origText, rawArtist, cached)) {
                hit = true;
            } else if (rawArtists.size() > 1 && g_cache.TryGetByTitleArtist(origText, rawArtists[0], cached)) {
                hit = true;
            }

            if (hit && cfg.IsAliasAllowed(cached.language, cached.title, cached.artist)) {
                if (!cached.title.empty() && cached.title != origText) {
                    ReplaceHString(outVal, cached.title);
                }
                // Teach artist_aliases even on a cache hit so playlist artist links get corrected immediately
                if (!rawArtists.empty() && !cached.artist.empty()) {
                    if (g_cache.RememberArtistAliasesFromList(rawArtists, cached.artist, cached.language) && subLinksId) {
                        PostVectorChanged(subLinksId);
                    }
                }
            } else {
                UiResolveJob job;
                if (IsAllDigitsAscii(desc.adamId)) {
                    job.kind = UiJobKind::SongByAdamId;
                    job.cacheKey = idKey;
                    job.adamId = desc.adamId;
                } else {
                    job.kind = UiJobKind::SongByText;
                    job.cacheKey = ToLowerW(TrimW(origText)) + L"|" + ToLowerW(TrimW(rawArtist)) + L"|";
                }
                job.rawTitle = origText;
                job.rawArtist = rawArtist;
                job.rawArtists = std::move(rawArtists);
                job.notifyIdentity = GetComIdentity(pThis);
                job.notifySubLinksIdentity = subLinksId;
                job.notifyProps = {L"Title", L"SubtitleLinks", L"TertiaryLinks", L""};
                EnqueueResolveJob(std::move(job), /*highPriority=*/false);
            }
        } else if (shortCls == L"AlbumDetailHeaderLockup" || shortCls == L"SquareLockup" ||
                   shortCls == L"TallArtworkPosterLockup" || shortCls == L"SquareArtworkPosterLockup" ||
                   shortCls == L"HorizontalLockup" || shortCls == L"TopSearchLockup" ||
                   shortCls == L"ArtistFeaturedContent") {
            if (!g_linkHookFound.load()) {
                DiscoverLockupLinks(pThis);
            }
            bool isAlbumOnlyCard = (shortCls == L"AlbumDetailHeaderLockup" || shortCls == L"SquareLockup" ||
                                    shortCls == L"TallArtworkPosterLockup" || shortCls == L"SquareArtworkPosterLockup");
            DescriptorInfo desc = ReadDescriptor(pThis);
            if (desc.isArtist) {
                std::wstring resolved;
                std::string lang;
                if (g_cache.TryGetArtistAlias(origText, resolved, lang) && cfg.IsLanguageAllowed(lang)) {
                    if (resolved != origText) ReplaceHString(outVal, resolved);
                }
            } else if ((desc.isAlbum || isAlbumOnlyCard) && IsAllDigitsAscii(desc.adamId)) {
                std::wstring albKey = L"album:" + Utf8ToWide(desc.adamId);
                ResolvedAlias cached;
                void* subLinksId = nullptr;
                if (g_cache.TryGet(albKey, cached) && cfg.IsAliasAllowed(cached.language, cached.title, cached.artist)) {
                    if (!cached.title.empty() && cached.title != origText) {
                        ReplaceHString(outVal, cached.title);
                    }
                    std::vector<std::wstring> rawArtists = ReadLockupAllArtists(pThis, &subLinksId);
                    if (!rawArtists.empty() && !cached.artist.empty()) {
                        if (g_cache.RememberArtistAliasesFromList(rawArtists, cached.artist, cached.language) && subLinksId) {
                            PostVectorChanged(subLinksId);
                        }
                    }
                } else {
                    std::vector<std::wstring> rawArtists = ReadLockupAllArtists(pThis, &subLinksId);
                    UiResolveJob job;
                    job.kind = UiJobKind::AlbumByAdamId;
                    job.cacheKey = albKey;
                    job.adamId = desc.adamId;
                    job.rawTitle = origText;
                    job.rawArtist = JoinArtistList(rawArtists);
                    job.rawArtists = std::move(rawArtists);
                    job.notifyIdentity = GetComIdentity(pThis);
                    job.notifySubLinksIdentity = subLinksId;
                    job.notifyProps = {L"Title", L"SubtitleLinks", L""};
                    EnqueueResolveJob(std::move(job), /*highPriority=*/false);
                }
            } else if (!isAlbumOnlyCard && IsAllDigitsAscii(desc.adamId)) {
                std::wstring idKey = L"id:" + Utf8ToWide(desc.adamId);
                ResolvedAlias cached;
                void* subLinksId = nullptr;
                if (g_cache.TryGet(idKey, cached) && cfg.IsAliasAllowed(cached.language, cached.title, cached.artist)) {
                    if (!cached.title.empty() && cached.title != origText) {
                        ReplaceHString(outVal, cached.title);
                    }
                    std::vector<std::wstring> rawArtists = ReadLockupAllArtists(pThis, &subLinksId);
                    if (!rawArtists.empty() && !cached.artist.empty()) {
                        if (g_cache.RememberArtistAliasesFromList(rawArtists, cached.artist, cached.language) && subLinksId) {
                            PostVectorChanged(subLinksId);
                        }
                    }
                } else {
                    std::vector<std::wstring> rawArtists = ReadLockupAllArtists(pThis, &subLinksId);
                    UiResolveJob job;
                    job.kind = UiJobKind::SongByAdamId;
                    job.cacheKey = idKey;
                    job.adamId = desc.adamId;
                    job.rawTitle = origText;
                    job.rawArtist = JoinArtistList(rawArtists);
                    job.rawArtists = std::move(rawArtists);
                    job.notifyIdentity = GetComIdentity(pThis);
                    job.notifySubLinksIdentity = subLinksId;
                    job.notifyProps = {L"Title", L"SubtitleLinks", L""};
                    EnqueueResolveJob(std::move(job), /*highPriority=*/false);
                }
            }
        }
    }

    t_inUiHook = false;
    return hr;
}

template <int N>
HRESULT STDMETHODCALLTYPE DynGetterThunk(void* pThis, HSTRING* outVal) {
    return HandleGetterHook(N, pThis, outVal);
}

using DynThunkPtr = HRESULT(STDMETHODCALLTYPE*)(void*, HSTRING*);
static const DynThunkPtr kDynThunks[kMaxDynHooks] = {
    &DynGetterThunk<0>,  &DynGetterThunk<1>,  &DynGetterThunk<2>,  &DynGetterThunk<3>,
    &DynGetterThunk<4>,  &DynGetterThunk<5>,  &DynGetterThunk<6>,  &DynGetterThunk<7>,
    &DynGetterThunk<8>,  &DynGetterThunk<9>,  &DynGetterThunk<10>, &DynGetterThunk<11>,
    &DynGetterThunk<12>, &DynGetterThunk<13>, &DynGetterThunk<14>, &DynGetterThunk<15>,
    &DynGetterThunk<16>, &DynGetterThunk<17>, &DynGetterThunk<18>, &DynGetterThunk<19>,
    &DynGetterThunk<20>, &DynGetterThunk<21>, &DynGetterThunk<22>, &DynGetterThunk<23>,
    &DynGetterThunk<24>, &DynGetterThunk<25>, &DynGetterThunk<26>, &DynGetterThunk<27>,
    &DynGetterThunk<28>, &DynGetterThunk<29>, &DynGetterThunk<30>, &DynGetterThunk<31>,
    &DynGetterThunk<32>, &DynGetterThunk<33>, &DynGetterThunk<34>, &DynGetterThunk<35>,
    &DynGetterThunk<36>, &DynGetterThunk<37>, &DynGetterThunk<38>, &DynGetterThunk<39>,
    &DynGetterThunk<40>, &DynGetterThunk<41>, &DynGetterThunk<42>, &DynGetterThunk<43>,
    &DynGetterThunk<44>, &DynGetterThunk<45>, &DynGetterThunk<46>, &DynGetterThunk<47>,
};

void FlushPendingHooks() {
    std::vector<PendingHook> batch;
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        if (g_pendingHooks.empty()) return;
        batch.swap(g_pendingHooks);
    }

    int applied = 0;
    for (const auto& item : batch) {
        if (item.kind == HookKind::PutDataContext) {
            if (Wh_SetFunctionHook(item.targetFn, reinterpret_cast<void*>(Hook_PutDataContext),
                                   reinterpret_cast<void**>(&Orig_PutDataContext))) {
                ++applied;
                LogDebug(L"[UI][Hook+] IFrameworkElement::put_DataContext");
            }
            continue;
        }
        if (item.kind == HookKind::AddPropChanged) {
            int idx = g_addInpcCount.load();
            if (idx < kMaxInpcHooks &&
                Wh_SetFunctionHook(item.targetFn, reinterpret_cast<void*>(kAddInpcThunks[idx]),
                                   reinterpret_cast<void**>(&g_addInpcOrig[idx]))) {
                g_addInpcCount.store(idx + 1);
                ++applied;
                LogDebug(L"[UI][Hook+] " + item.tag);
            }
            continue;
        }
        if (item.kind == HookKind::RemovePropChanged) {
            int idx = g_remInpcCount.load();
            if (idx < kMaxInpcHooks &&
                Wh_SetFunctionHook(item.targetFn, reinterpret_cast<void*>(kRemInpcThunks[idx]),
                                   reinterpret_cast<void**>(&g_remInpcOrig[idx]))) {
                g_remInpcCount.store(idx + 1);
                ++applied;
                LogDebug(L"[UI][Hook+] " + item.tag);
            }
            continue;
        }
        if (item.kind == HookKind::AddVecChanged) {
            int idx = g_addVecCount.load();
            if (idx < kMaxVecHooks &&
                Wh_SetFunctionHook(item.targetFn, reinterpret_cast<void*>(kAddVecThunks[idx]),
                                   reinterpret_cast<void**>(&g_addVecOrig[idx]))) {
                g_addVecCount.store(idx + 1);
                ++applied;
                LogDebug(L"[UI][Hook+] " + item.tag);
            }
            continue;
        }
        if (item.kind == HookKind::RemoveVecChanged) {
            int idx = g_remVecCount.load();
            if (idx < kMaxVecHooks &&
                Wh_SetFunctionHook(item.targetFn, reinterpret_cast<void*>(kRemVecThunks[idx]),
                                   reinterpret_cast<void**>(&g_remVecOrig[idx]))) {
                g_remVecCount.store(idx + 1);
                ++applied;
                LogDebug(L"[UI][Hook+] " + item.tag);
            }
            continue;
        }

        int idx = g_dynCount.load();
        if (idx >= kMaxDynHooks) continue;
        g_dynRole[idx] = item.role;
        if (Wh_SetFunctionHook(item.targetFn, reinterpret_cast<void*>(kDynThunks[idx]),
                               reinterpret_cast<void**>(&g_dynOrig[idx]))) {
            g_dynCount.store(idx + 1);
            ++applied;
            LogDebug(L"[UI][Hook+] " + item.tag);
        }
    }

    if (applied > 0) {
        if (Wh_ApplyHookOperations()) {
            LogDebug(L"[UI] 新增 " + std::to_wstring(applied) + L" 个客户端 UI Hook 已生效");
        }
    }
}

bool TryQueueNowPlayingHooks() {
    void* factory = GetAmpServicesFactory(L"AMP.Services.Player");
    if (!factory) return false;

    void* statics = nullptr;
    HRESULT hr = reinterpret_cast<IUnknown*>(factory)->QueryInterface(IID_IPlayerStatics, &statics);
    reinterpret_cast<IUnknown*>(factory)->Release();
    if (FAILED(hr) || !statics) return false;

    using GetObjFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
    void* playerObj = nullptr;
    hr = GetVtableMethod<GetObjFn>(statics, 6)(statics, &playerObj);
    reinterpret_cast<IUnknown*>(statics)->Release();
    if (FAILED(hr) || !playerObj) return false;

    void* iplayer = nullptr;
    hr = reinterpret_cast<IUnknown*>(playerObj)->QueryInterface(IID_IPlayer, &iplayer);
    reinterpret_cast<IUnknown*>(playerObj)->Release();
    if (FAILED(hr) || !iplayer) return false;

    void* npObj = nullptr;
    hr = GetVtableMethod<GetObjFn>(iplayer, 6)(iplayer, &npObj);
    reinterpret_cast<IUnknown*>(iplayer)->Release();
    if (FAILED(hr) || !npObj) return false;

    void* inp = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(npObj)->QueryInterface(IID_INowPlayingItem, &inp)) && inp) {
        QueueHook(GetVtableMethod<void*>(inp, 6), L"NowPlayingItem::Subtitle", HookKind::Getter, GetterRole::NowPlayingSubtitle);
        QueueHook(GetVtableMethod<void*>(inp, 7), L"NowPlayingItem::Artist", HookKind::Getter, GetterRole::NowPlayingArtist);
        QueueHook(GetVtableMethod<void*>(inp, 8), L"NowPlayingItem::Album", HookKind::Getter, GetterRole::NowPlayingAlbum);
        QueueHook(GetVtableMethod<void*>(inp, 19), L"NowPlayingItem::Name", HookKind::Getter, GetterRole::NowPlayingTitle);
        reinterpret_cast<IUnknown*>(inp)->Release();
    }

    void* ititled = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(npObj)->QueryInterface(IID_ITitledComponent, &ititled)) && ititled) {
        QueueHook(GetVtableMethod<void*>(ititled, 6), L"NowPlayingItem::Title", HookKind::Getter, GetterRole::NowPlayingTitle);
        reinterpret_cast<IUnknown*>(ititled)->Release();
    }

    void* inpc = nullptr;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(npObj)->QueryInterface(IID_INotifyPropertyChanged, &inpc)) && inpc) {
        QueueHook(GetVtableMethod<void*>(inpc, 6), L"NowPlayingItem::add_PropChanged", HookKind::AddPropChanged);
        QueueHook(GetVtableMethod<void*>(inpc, 7), L"NowPlayingItem::remove_PropChanged", HookKind::RemovePropChanged);
        reinterpret_cast<IUnknown*>(inpc)->Release();
    }

    reinterpret_cast<IUnknown*>(npObj)->Release();
    return true;
}

std::atomic<HHOOK> g_bootstrapMsgHook{nullptr};

struct FindMainWndCtx {
    DWORD pid;
    HWND bestHwnd;
};

BOOL CALLBACK EnumMainWndProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<FindMainWndCtx*>(lParam);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;

    wchar_t cls[128] = {};
    GetClassNameW(hwnd, cls, 128);
    if (wcscmp(cls, L"WinUIDesktopWin32WindowClass") == 0) {
        ctx->bestHwnd = hwnd;
        return FALSE;
    }
    if (!ctx->bestHwnd) {
        ctx->bestHwnd = hwnd;
    }
    return TRUE;
}

LRESULT CALLBACK UiBootstrapGetMsgProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code >= 0 && !g_uiBootstrapped.load() && !g_unloading.load()) {
        BootstrapMainWindowOnUiThread();
    }
    HHOOK h = g_bootstrapMsgHook.load();
    return CallNextHookEx(h, code, wParam, lParam);
}

void TryTriggerUiThreadBootstrap() {
    if (g_uiBootstrapped.load()) {
        HHOOK oldHook = g_bootstrapMsgHook.exchange(nullptr);
        if (oldHook) UnhookWindowsHookEx(oldHook);
        return;
    }
    if (GetModuleHandleW(L"AMP.Utils.dll") == nullptr) return;

    FindMainWndCtx ctx{GetCurrentProcessId(), nullptr};
    EnumWindows(EnumMainWndProc, reinterpret_cast<LPARAM>(&ctx));
    if (!ctx.bestHwnd) return;

    DWORD uiTid = GetWindowThreadProcessId(ctx.bestHwnd, nullptr);
    if (!uiTid) return;

    if (!g_bootstrapMsgHook.load()) {
        HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, UiBootstrapGetMsgProc, nullptr, uiTid);
        if (hook) {
            g_bootstrapMsgHook.store(hook);
            PostMessageW(ctx.bestHwnd, WM_NULL, 0, 0);
        }
    } else {
        PostMessageW(ctx.bestHwnd, WM_NULL, 0, 0);
    }
}

void StartUiHookManager() {
    // Start 3 bounded async resolver workers
    for (int i = 0; i < 3; ++i) {
        g_activeWorkers++;
        std::thread([]() {
            struct Guard { ~Guard() { g_activeWorkers--; } } guard;
            ResolverWorkerLoop();
        }).detach();
    }

    // Start hook discovery & flush coordinator thread
    g_activeWorkers++;
    std::thread([]() {
        struct Guard { ~Guard() { g_activeWorkers--; } } guard;

        bool roInit = g_winrt.RoInitialize ? SUCCEEDED(g_winrt.RoInitialize(1)) : false;
        bool npQueued = false;
        while (!g_unloading.load()) {
            Sleep(400);
            if (g_unloading.load()) break;
            if (GetModuleHandleW(L"AMP.Services.dll") == nullptr) continue;

            TryTriggerUiThreadBootstrap();
            if (!npQueued) {
                npQueued = TryQueueNowPlayingHooks();
            }
            FlushPendingHooks();
        }
        HHOOK oldHook = g_bootstrapMsgHook.exchange(nullptr);
        if (oldHook) UnhookWindowsHookEx(oldHook);
        if (roInit && g_winrt.RoUninitialize) g_winrt.RoUninitialize();
    }).detach();
}

void ShutdownUiHooks() {
    HHOOK oldHook = g_bootstrapMsgHook.exchange(nullptr);
    if (oldHook) UnhookWindowsHookEx(oldHook);
    g_jobCv.notify_all();
    if (g_uiBridgeHwnd) {
        DestroyWindow(g_uiBridgeHwnd);
        g_uiBridgeHwnd = nullptr;
    }
    if (g_pceaFactory) {
        reinterpret_cast<IUnknown*>(g_pceaFactory)->Release();
        g_pceaFactory = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(g_inpcMutex);
        for (auto& kv : g_inpcSubs) {
            for (auto& sub : kv.second) {
                if (sub.handler) reinterpret_cast<IUnknown*>(sub.handler)->Release();
            }
        }
        g_inpcSubs.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_vecMutex);
        for (auto& kv : g_vecSubs) {
            for (auto& sub : kv.second) {
                if (sub.handler) reinterpret_cast<IUnknown*>(sub.handler)->Release();
            }
        }
        g_vecSubs.clear();
    }
}

} // namespace InAppUi

void LoadSettings() {
    ScopeConfig next;
    next.enableInAppUiRewrite = Wh_GetIntSetting(L"enableInAppUiRewrite") != 0;
    next.allowJapanese = Wh_GetIntSetting(L"allowJapanese") != 0;
    next.allowEnglish = Wh_GetIntSetting(L"allowEnglish") != 0;
    next.allowKorean = Wh_GetIntSetting(L"allowKorean") != 0;
    next.allowChinese = Wh_GetIntSetting(L"allowChinese") != 0;
    next.allowOtherNonLatin = Wh_GetIntSetting(L"allowOtherNonLatin") != 0;
    next.romajiOnly = Wh_GetIntSetting(L"romajiOnly") != 0;
    next.restoreJapaneseHanTitles = Wh_GetIntSetting(L"restoreJapaneseHanTitles") != 0;
    next.enableWebCatalogApi = Wh_GetIntSetting(L"enableWebCatalogApi") != 0;
    next.preserveArtistAlbumDash = Wh_GetIntSetting(L"preserveArtistAlbumDash") != 0;
    next.enableDebugLog = Wh_GetIntSetting(L"enableDebugLog") != 0;

    PCWSTR sf = Wh_GetStringSetting(L"accountStorefront");
    if (sf) {
        next.accountStorefront = WideToUtf8(sf);
        Wh_FreeStringSetting(sf);
    }

    bool clearCache = Wh_GetIntSetting(L"clearCacheOnReload") != 0;

    {
        std::lock_guard<std::mutex> lock(g_configMutex);
        g_config = next;
    }

    if (clearCache) {
        g_cache.Clear();
        Wh_Log(L"[TitleScope] 已清空本地缓存");
    } else {
        g_cache.PruneDisallowed(next);
    }
}

bool InstallSmtcHooksOnWorkerThread() {
    if (!g_winrt.Load()) {
        Wh_Log(L"[TitleScope] 无法加载 combase.dll");
        return false;
    }

    bool roInitCalled = false;
    if (g_winrt.RoInitialize) {
        HRESULT initHr = g_winrt.RoInitialize(1); // RO_INIT_MULTITHREADED on worker thread ONLY
        roInitCalled = SUCCEEDED(initHr);
    }

    ScopedHString className(L"Windows.Media.Playback.MediaPlayer");
    IUnknown* player = nullptr;
    HRESULT hr = g_winrt.RoActivateInstance(className.Get(), &player);
    if (FAILED(hr) || !player) {
        Wh_Log(L"[TitleScope] RoActivateInstance(MediaPlayer) 失败: 0x%08X", static_cast<unsigned>(hr));
        if (roInitCalled && g_winrt.RoUninitialize) g_winrt.RoUninitialize();
        return false;
    }

    bool ok = false;
    void* player2 = nullptr;
    if (SUCCEEDED(player->QueryInterface(IID_IMediaPlayer2, &player2)) && player2) {
        using GetSmtcFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
        void* smtc = nullptr;
        if (SUCCEEDED(GetVtableMethod<GetSmtcFn>(player2, 6)(player2, &smtc)) && smtc) {
            using GetUpdaterFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
            void* updater = nullptr;
            if (SUCCEEDED(GetVtableMethod<GetUpdaterFn>(smtc, 8)(smtc, &updater)) && updater) {
                void* updateFn = GetVtableMethod<void*>(updater, 17);
                if (Wh_SetFunctionHook(updateFn, reinterpret_cast<void*>(Hooked_DisplayUpdater_Update),
                                       reinterpret_cast<void**>(&Original_DisplayUpdater_Update))) {
                    ok = true;
                    Wh_Log(L"[TitleScope] 已注册 ISystemMediaTransportControlsDisplayUpdater::Update Hook");
                }
                reinterpret_cast<IUnknown*>(updater)->Release();
            }

            void* smtc2 = nullptr;
            if (SUCCEEDED(reinterpret_cast<IUnknown*>(smtc)->QueryInterface(IID_ISystemMediaTransportControls2, &smtc2)) && smtc2) {
                void* timelineFn = GetVtableMethod<void*>(smtc2, 12);
                if (Wh_SetFunctionHook(timelineFn, reinterpret_cast<void*>(Hooked_Smtc2_UpdateTimeline),
                                       reinterpret_cast<void**>(&Original_Smtc2_UpdateTimeline))) {
                    Wh_Log(L"[TitleScope] 已注册 ISystemMediaTransportControls2::UpdateTimelineProperties 观察器");
                }
                reinterpret_cast<IUnknown*>(smtc2)->Release();
            }

            reinterpret_cast<IUnknown*>(smtc)->Release();
        }
        reinterpret_cast<IUnknown*>(player2)->Release();
    }

    player->Release();

    if (ok) {
        if (Wh_ApplyHookOperations()) {
            Wh_Log(L"[TitleScope] SMTC 原地改写 Hook 已生效");
        } else {
            Wh_Log(L"[TitleScope] Wh_ApplyHookOperations 失败");
            ok = false;
        }
    }

    if (roInitCalled && g_winrt.RoUninitialize) {
        g_winrt.RoUninitialize();
    }

    return ok;
}

} // namespace

BOOL Wh_ModInit() {
    Wh_Log(L"[TitleScope] 初始化 Apple Music 原地区标题增强 Mod v2.0.6 (UI + SMTC)...");
    g_unloading.store(false);
    g_cache.Load();
    LoadSettings();

    g_activeWorkers++;
    std::thread([]() {
        struct Guard {
            ~Guard() { g_activeWorkers--; }
        } guard;

        // Wait briefly for AppleMusic.exe WinUI3/STA startup to finish.
        for (int i = 0; i < 15 && !g_unloading.load(); i++) {
            Sleep(100);
        }
        if (g_unloading.load()) return;

        InstallSmtcHooksOnWorkerThread();
        InAppUi::StartUiHookManager();
    }).detach();

    return TRUE;
}

void Wh_ModUninit() {
    g_unloading.store(true);
    ++g_trackGeneration;
    InAppUi::g_jobCv.notify_all();
    for (int i = 0; i < 50 && g_activeWorkers.load() > 0; i++) {
        Sleep(50);
    }
    InAppUi::ShutdownUiHooks();
    g_cache.FlushNegatives();
    Wh_Log(L"[TitleScope] Mod 已卸载");
}

void Wh_ModSettingsChanged() {
    LoadSettings();
    g_cache.ClearNegative();
    std::lock_guard<std::mutex> lock(g_stateMutex);
    g_lastRawKey.clear();
    g_lastAppliedTitle.clear();
    g_lastAppliedArtist.clear();
    Wh_Log(L"[TitleScope] 设置已热更新");
}
