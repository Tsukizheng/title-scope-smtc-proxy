// ==WindhawkMod==
// @id              apple-music-title-scope
// @name            Apple Music 原地区标题增强 (SMTC)
// @description     原地修正 Windows 版 Apple Music 输出到 SMTC 的歌曲名、艺人名与专辑名，保留原生封面与时间轴
// @version         1.0.0
// @author          Tsukizheng
// @github          https://github.com/Tsukizheng/title-scope-smtc-proxy
// @include         AppleMusic.exe
// @architecture    x86-64
// @compilerOptions -lwinhttp -lole32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Apple Music 原地区标题增强 (SMTC 原地改写版)

本 Mod 将 Android 版 AM++ (https://github.com/Zennmn/AM-plus-plus)
的核心原地区修正策略移植到 Windows，直接在 `AppleMusic.exe` 进程内 Hook WinRT
`ISystemMediaTransportControlsDisplayUpdater::Update`，**原地改写** Apple Music 自己发出的 SMTC 元数据。

## 为什么选择原地改写？
- **保留 Apple Music 原生 `SourceAppUserModelId`**：Lyricify、LyricsBlossom 等歌词软件针对桌面端 Apple Music 的时间戳补偿与专属优化全部自动生效。
- **保留原生封面与时间轴**：完全不触碰 `Thumbnail` 与 `TimelineProperties`，切歌封面与进度同步零延迟、无残留。
- **无重复会话**：系统控制中心、锁屏、蓝牙设备、歌词软件全部无感生效，不会多出第二个媒体卡片。

## 使用方式
1. 安装 [Windhawk](https://windhawk.net/)。
2. 点击右下角 **Create a new mod**，将本文件内容完整粘贴并点击 **Compile mod**。
3. 重启 Windows 版 Apple Music 即可生效；可在 Mod 的 **Settings** 页调整语言白名单与地区，在 **Logs** 页查看实时解析日志。
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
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
  $name: 保留「艺人 — 专辑」合并格式
  $description: 关闭时将修正后的艺人名和专辑名分别写入 Artist 与 AlbumTitle；开启时若原字段含「 — 」则按原格式拼回 Artist
- enableDebugLog: true
  $name: 输出详细诊断日志
  $description: 在 Windhawk Mod Logs 中打印每首曲目的 SMTC 接收与目录解析详情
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
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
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
// Minimal WinRT COM ABI definitions (exact IIDs & vtable slots from Windows 10 SDK)
// ============================================================================

using HSTRING = void*;

struct WinRtApi {
    using RoInitializeFn = HRESULT(WINAPI*)(int initType);
    using RoUninitializeFn = void(WINAPI*)();
    using RoActivateInstanceFn = HRESULT(WINAPI*)(HSTRING activatableClassId, IUnknown** instance);
    using WindowsCreateStringFn = HRESULT(WINAPI*)(LPCWSTR sourceString, UINT32 length, HSTRING* string);
    using WindowsDeleteStringFn = HRESULT(WINAPI*)(HSTRING string);
    using WindowsGetStringRawBufferFn = PCWSTR(WINAPI*)(HSTRING string, UINT32* length);

    HMODULE combase = nullptr;
    RoInitializeFn RoInitialize = nullptr;
    RoUninitializeFn RoUninitialize = nullptr;
    RoActivateInstanceFn RoActivateInstance = nullptr;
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
        WindowsCreateString = reinterpret_cast<WindowsCreateStringFn>(GetProcAddress(combase, "WindowsCreateString"));
        WindowsDeleteString = reinterpret_cast<WindowsDeleteStringFn>(GetProcAddress(combase, "WindowsDeleteString"));
        WindowsGetStringRawBuffer = reinterpret_cast<WindowsGetStringRawBufferFn>(GetProcAddress(combase, "WindowsGetStringRawBuffer"));
        return RoActivateInstance && WindowsCreateString && WindowsDeleteString && WindowsGetStringRawBuffer;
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
        if (ContainsCjkKanaOrHangul(locArtist) || !ContainsLatinLetter(locArtist)) return false;
        if (!ContainsKana(aliasArtist) && !ContainsHan(aliasArtist)) return false;
        auto na = NormalizeAsciiAlphaNum(aliasTitle);
        auto nl = NormalizeAsciiAlphaNum(locTitle);
        return !na.empty() && na == nl;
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

    void Load() {
        std::lock_guard<std::mutex> lock(mtx);
        if (dataDir.empty()) InitDir();
        if (dataDir.empty()) return;

        tracks.clear();
        artistLangs.clear();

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
                    tracks[Utf8ToWide(cols[0])] = std::move(a);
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
    }

    bool TryGet(const std::wstring& key, ResolvedAlias& out) {
        std::lock_guard<std::mutex> lock(mtx);
        auto it = tracks.find(key);
        if (it == tracks.end()) return false;
        out = it->second;
        return true;
    }

    void Put(const std::wstring& key, const ResolvedAlias& val) {
        std::lock_guard<std::mutex> lock(mtx);
        tracks[key] = val;
        PersistLocked();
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

    bool IsNegativelyCached(const std::wstring& key) {
        std::lock_guard<std::mutex> lock(mtx);
        auto it = negativeEntries.find(key);
        if (it == negativeEntries.end()) return false;
        if (std::chrono::steady_clock::now() < it->second) return true;
        negativeEntries.erase(it);
        return false;
    }

    void PutNegative(const std::wstring& key, bool isTransient) {
        std::lock_guard<std::mutex> lock(mtx);
        auto ttl = isTransient ? std::chrono::seconds(5) : std::chrono::hours(24);
        negativeEntries[key] = std::chrono::steady_clock::now() + ttl;
    }

    void ClearNegative() {
        std::lock_guard<std::mutex> lock(mtx);
        negativeEntries.clear();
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
        if (changed) PersistLocked();
    }

    void Clear() {
        std::lock_guard<std::mutex> lock(mtx);
        tracks.clear();
        artistLangs.clear();
        negativeEntries.clear();
        PersistLocked();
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

std::vector<CatalogSong> SearchWebCatalog(
    const std::wstring& term, const std::string& storefront, const std::string& lang, int limit) {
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
    std::string path = "/search?term=" + UrlEncodeUtf8(WideToUtf8(term)) +
                       "&country=" + UrlEncodeUtf8(country) +
                       "&entity=song&limit=" + std::to_string(limit);
    if (!lang.empty()) path += "&lang=" + UrlEncodeUtf8(lang);
    auto resp = HttpGet(L"itunes.apple.com", Utf8ToWide(path));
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
    if (list.empty()) return std::nullopt;
    return list[0];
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
    const std::vector<CatalogSong>& candidates) {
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
                score += 45; posSignals++;
            } else if (cArtist.find(nArtist) != std::wstring::npos || nArtist.find(cArtist) != std::wstring::npos) {
                score += 25; posSignals++;
            } else if (aCjk != ScopeConfig::ContainsCjkKanaOrHangul(c.artist)) {
                score += 0;
            } else {
                score -= 15;
            }
        }

        if (!nAlbum.empty() && !cAlbum.empty()) {
            if (cAlbum == nAlbum) { score += 25; posSignals++; }
            else if (cAlbum.find(nAlbum) != std::wstring::npos || nAlbum.find(cAlbum) != std::wstring::npos) {
                score += 12; posSignals++;
            }
        }

        if (durationMs > 1000 && c.durationMs > 1000) {
            int64_t diff = std::llabs(durationMs - c.durationMs);
            if (diff <= 2500) { score += 35; posSignals++; }
            else if (diff <= 5000) { score += 18; posSignals++; }
            else if (diff >= 20000) { score -= 20; }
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
    if (cfg.enableWebCatalogApi) {
        auto webCands = SearchWebCatalog(query, sf, webLang, 10);
        if (webCands.empty() && !artist.empty()) {
            webCands = SearchWebCatalog(title, sf, webLang, 10);
        }
        accountSong = SelectBestCandidate(title, artist, album, durationMs, webCands);
        if (accountSong) {
            LogDebug(L"[Catalog] Web API 命中: id=" + Utf8ToWide(accountSong->trackId) +
                     L", isrc=" + Utf8ToWide(accountSong->isrc));
        }
    }

    if (!accountSong) {
        auto cands = SearchItunes(query, sf, itunesLang, 10);
        if (cands.empty()) cands = SearchItunes(query, sf, "", 10);
        if (cands.empty() && !artist.empty()) cands = SearchItunes(title, sf, itunesLang, 10);
        if (cands.empty() && sf != "us") cands = SearchItunes(query, "us", "en_us", 10);
        if (cands.empty() && cfg.allowJapanese && sf != "jp") {
            cands = SearchItunes(query, "jp", "ja_jp", 10);
            if (cands.empty() && !artist.empty() && durationMs > 1000) {
                cands = SearchItunes(artist, "jp", "ja_jp", 25);
            }
        }
        accountSong = SelectBestCandidate(title, artist, album, durationMs, cands);
        if (accountSong && cfg.enableWebCatalogApi && accountSong->isrc.empty()) {
            if (auto enriched = FetchWebCatalogSingle("/v1/catalog/" + sf + "/songs/" + accountSong->trackId + "?l=" + webLang)) {
                if (!enriched->isrc.empty()) accountSong->isrc = enriched->isrc;
                if (!enriched->genres.empty()) accountSong->genres = enriched->genres;
            }
        }
    }

    if (!accountSong) {
        LogDebug(L"[Catalog] 未找到匹配曲目: " + query);
        return std::nullopt;
    }

    // Determine target original language
    if (ScopeConfig::HasConflictingRegionalEvidence(accountSong->genres, accountSong->isrc)) {
        LogDebug(L"[跳过] 地区流派与 ISRC 冲突: " + title + L" - " + artist);
        return std::nullopt;
    }

    std::string targetLang = cfg.InferOriginalLanguage(accountSong->genres, accountSong->isrc);
    if (targetLang.empty() && !knownArtistLang.empty() && cfg.IsLanguageAllowed(knownArtistLang)) {
        targetLang = knownArtistLang;
    }
    if (targetLang.empty()) {
        targetLang = cfg.InferAlbumOriginalLanguage(accountSong->genres, title, artist);
    }
    if (targetLang.empty() && cfg.allowJapanese && !ScopeConfig::ContainsCjkKanaOrHangul(accountSong->title)) {
        bool hasCnKr = false;
        for (const auto& g : accountSong->genres) if (ScopeConfig::IsChineseOrKoreanGenre(g)) hasCnKr = true;
        if (!hasCnKr) targetLang = "ja-JP";
    }

    if (targetLang.empty() || !cfg.IsLanguageAllowed(targetLang)) return std::nullopt;
    if (ScopeConfig::IsConflictingEnglishAliasForKnownLanguage(targetLang, knownArtistLang)) return std::nullopt;

    auto mapping = StorefrontForTargetLang(targetLang);
    if (!mapping) return std::nullopt;
    auto [targetSf, targetItunesLang] = *mapping;

    std::optional<CatalogSong> localized;
    if (cfg.enableWebCatalogApi) {
        localized = FetchWebCatalogSingle("/v1/catalog/" + targetSf + "/songs/" + accountSong->trackId + "?l=" + targetLang);
        if (!accountSong->isrc.empty() &&
            (!localized || ScopeConfig::IsSuspiciousJapaneseLatinFallback(targetLang, localized->title, accountSong->title))) {
            auto isrcCands = FetchWebCatalogSongs("/v1/catalog/" + targetSf + "/songs?filter[isrc]=" +
                                                  UrlEncodeUtf8(accountSong->isrc) + "&l=" + targetLang);
            // Multi-release ISRC disambiguation (album match + relaxed 15s duration tolerance + native script bonus)
            std::wstring normAccAlbum = NormalizeComparableW(StripAlbumSuffix(accountSong->album));
            int bestScore = -9999;
            const CatalogSong* bestIsrc = nullptr;
            for (const auto& c : isrcCands) {
                if (ScopeConfig::IsSuspiciousJapaneseLatinFallback(targetLang, c.title, accountSong->title)) continue;
                int score = 0;
                if (!accountSong->trackId.empty() && accountSong->trackId == c.trackId) score += 80;
                std::wstring cAlbum = NormalizeComparableW(StripAlbumSuffix(c.album));
                if (!normAccAlbum.empty() && !cAlbum.empty()) {
                    if (cAlbum == normAccAlbum) score += 45;
                    else if (cAlbum.find(normAccAlbum) != std::wstring::npos || normAccAlbum.find(cAlbum) != std::wstring::npos) score += 22;
                }
                if (accountSong->durationMs > 1000 && c.durationMs > 1000) {
                    int64_t diff = std::llabs(accountSong->durationMs - c.durationMs);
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

        // AM++ v1.7.6-beta global fallback: query "us" storefront with ?l={targetLang} when original storefront 404s.
        if (!localized && targetSf != "us") {
            auto usLocalized = FetchWebCatalogSingle("/v1/catalog/us/songs/" + accountSong->trackId + "?l=" + targetLang);
            if (usLocalized && !ScopeConfig::IsSuspiciousJapaneseLatinFallback(targetLang, usLocalized->title, accountSong->title)) {
                localized = std::move(usLocalized);
                LogDebug(L"[Catalog] US 全球兜底命中: " + localized->title + L" - " + localized->artist);
            }
        }
    }

    if (!localized) {
        localized = LookupItunes(accountSong->trackId, targetSf, targetItunesLang);
    }

    if (!localized && !accountSong->title.empty()) {
        std::wstring q = accountSong->artist.empty() ? accountSong->title : (accountSong->title + L" " + accountSong->artist);
        std::vector<CatalogSong> targetCands;
        if (cfg.enableWebCatalogApi) targetCands = SearchWebCatalog(q, targetSf, targetLang, 8);
        if (targetCands.empty()) targetCands = SearchItunes(q, targetSf, targetItunesLang, 8);
        localized = SelectBestCandidate(accountSong->title, accountSong->artist, accountSong->album, accountSong->durationMs, targetCands);
    }

    if (!localized) return std::nullopt;

    ResolvedAlias alias;
    alias.language = targetLang;
    alias.title = localized->title;
    alias.artist = localized->artist;
    alias.album = localized->album;
    alias.trackId = localized->trackId;
    alias.isrc = !localized->isrc.empty() ? localized->isrc : accountSong->isrc;

    if (!IsAliasAcceptable(alias, title, artist, cfg)) {
        LogDebug(L"[过滤] 别名未通过校验: " + alias.title + L" - " + alias.artist);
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
std::atomic<bool> g_unloading{false};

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
        g_cache.RememberArtistLang(parsed.cleanArtist, resolved->language);
        g_cache.RememberArtistLang(resolved->artist, resolved->language);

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
                LogDebug(L"[原地修正] " + parsed.cleanTitle + L" - " + parsed.cleanArtist +
                         L" ==> " + resolved->title + L" - " + resolved->artist +
                         L" (" + Utf8ToWide(resolved->language) + L")");
            }
        }
    }).detach();

    return hr;
}

void LoadSettings() {
    ScopeConfig next;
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
            // Hook ISMTControlsDisplayUpdater::Update (slot 17)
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

            // Optionally hook ISMTControls2::UpdateTimelineProperties (slot 12) to capture track duration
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
    Wh_Log(L"[TitleScope] 初始化 Apple Music 原地区标题增强 Mod...");
    g_unloading.store(false);
    g_cache.Load();
    LoadSettings();

    // Never call RoInitialize / RoActivateInstance on AppleMusic.exe's startup main thread
    // (doing so changes the main thread COM apartment to MTA and crashes WinUI 3 initialization).
    // Defer COM activation + hook installation to a dedicated worker thread after startup settles.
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
    }).detach();

    return TRUE;
}

void Wh_ModUninit() {
    g_unloading.store(true);
    ++g_trackGeneration;
    for (int i = 0; i < 40 && g_activeWorkers.load() > 0; i++) {
        Sleep(50);
    }
    Wh_Log(L"[TitleScope] Mod 已卸载");
}

void Wh_ModSettingsChanged() {
    LoadSettings();
    std::lock_guard<std::mutex> lock(g_stateMutex);
    g_lastRawKey.clear();
    g_lastAppliedTitle.clear();
    g_lastAppliedArtist.clear();
    Wh_Log(L"[TitleScope] 设置已热更新");
}
