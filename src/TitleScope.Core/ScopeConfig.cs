using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace TitleScope.Core;

/// <summary>
/// Configuration and original-region title correction policy ported from the Android AM++ TitleScope plugin.
/// </summary>
public sealed record ScopeConfig
{
    public const string FileName = "config.json";

    public bool AllowJapanese { get; init; } = true;
    public bool AllowKorean { get; init; } = false;
    public bool AllowChinese { get; init; } = false;
    public bool AllowEnglish { get; init; } = true;
    public bool AllowOtherNonLatin { get; init; } = false;
    public bool RomajiOnly { get; init; } = true;
    public bool FilterCachedAliases { get; init; } = true;
    public bool RestoreJapaneseHanTitles { get; init; } = true;

    /// <summary>
    /// Storefront of the user's Apple Music account (e.g. "cn", "hk", "tw", "us", "jp").
    /// Used for initial catalog search so localized titles match accurately.
    /// </summary>
    public string AccountStorefront { get; init; } = "cn";

    /// <summary>
    /// Whether to use the public Apple Music web catalog API to obtain ISRC and full genre metadata.
    /// Falls back to iTunes Search/Lookup API automatically when unavailable.
    /// </summary>
    public bool EnableAppleMusicWebCatalogApi { get; init; } = true;

    /// <summary>
    /// Apple Music on Windows sometimes puts "Artist — Album" into SMTC's Artist field.
    /// When enabled, splits out the real artist and album name cleanly before resolution and output.
    /// </summary>
    public bool NormalizeAppleMusicArtistField { get; init; } = true;

    /// <summary>
    /// Comma-separated case-insensitive substrings used to identify Apple Music SMTC sessions.
    /// </summary>
    public string TargetAppIdKeywords { get; init; } = "AppleMusic,AppleInc.AppleMusicWin";

    public bool StartMinimized { get; init; } = false;
    public bool AutoStartWithWindows { get; init; } = false;

    private static readonly HashSet<string> WesternIsrcCountries = new(StringComparer.OrdinalIgnoreCase)
    {
        "US", "GB", "UK", "CA", "AU", "NZ", "IE", "QM", "QZ", "GX", "BX",
        "SE", "NO", "DK", "FI", "IS", "NL", "BE", "DE", "AT", "CH", "FR",
        "ES", "PT", "IT", "PL", "CZ", "HU", "RO", "HR", "SK", "SI", "EE",
        "LV", "LT", "LU", "MT", "CY", "MX", "BR", "AR", "CL", "CO", "ZA",
        "JM", "BB", "TT", "PR"
    };

    private static readonly string[] OtherRegionalGenreMarkers =
    [
        "britpop", "french pop", "german pop", "latin", "latin pop", "brazilian", "mpb",
        "indian pop", "bollywood", "thai pop", "russian pop", "arabic pop"
    ];

    private static readonly string[] CjkOrAsianGenreMarkers =
    [
        "j-pop", "j-rock", "k-pop", "k-rock", "k-indie", "k-hip-hop",
        "c-pop", "mandopop", "cantopop", "cantopop/hk-pop", "tai-pop",
        "japanese", "korean", "chinese", "hong kong", "taiwan",
        "anime", "アニメ", "enka", "kayokyoku", "歌謡曲", "thai", "bollywood", "indian",
        "arabic", "russian",
        "日本", "日语", "日語", "韩国", "韓國", "韩语", "韓語",
        "国语", "國語", "华语", "華語", "粤语", "粵語", "中文",
        "中国", "中國", "台湾", "台灣", "香港", "亚洲", "亞洲",
        "演歌", "歌谣", "歌謠",
        "动漫", "動漫", "动画", "動畫"
    ];

    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        WriteIndented = true,
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull
    };

    public static ScopeConfig Defaults() => new();

    public string GetNormalizedStorefront()
    {
        var sf = (AccountStorefront ?? "cn").Trim().ToLowerInvariant();
        return sf.Length == 2 ? sf : "cn";
    }

    public IReadOnlyList<string> GetTargetAppKeywords()
    {
        if (string.IsNullOrWhiteSpace(TargetAppIdKeywords))
        {
            return ["AppleMusic", "AppleInc.AppleMusicWin"];
        }

        return TargetAppIdKeywords
            .Split([',', ';', '\n', '\r'], StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
            .Where(s => !string.IsNullOrWhiteSpace(s))
            .ToArray();
    }

    public bool MatchesTargetSourceApp(string? sourceAppUserModelId)
    {
        if (string.IsNullOrWhiteSpace(sourceAppUserModelId))
        {
            return false;
        }

        foreach (var keyword in GetTargetAppKeywords())
        {
            if (sourceAppUserModelId.Contains(keyword, StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }
        }

        return false;
    }

    /// <summary>
    /// Checks whether a catalog language tag (e.g. "ja-JP", "ko-KR", "zh-Hans-CN", "en-US") is allowed.
    /// </summary>
    public bool IsLanguageAllowed(string? rawLanguage)
    {
        if (string.IsNullOrWhiteSpace(rawLanguage))
        {
            return false;
        }

        var norm = rawLanguage.Trim().ToLowerInvariant();
        if (norm == "ja" || norm.StartsWith("ja-", StringComparison.Ordinal))
        {
            return AllowJapanese;
        }

        if (norm == "ko" || norm.StartsWith("ko-", StringComparison.Ordinal))
        {
            return AllowKorean;
        }

        if (norm == "zh" || norm.StartsWith("zh-", StringComparison.Ordinal))
        {
            return AllowChinese;
        }

        if (norm == "en" || norm.StartsWith("en-", StringComparison.Ordinal))
        {
            return AllowEnglish;
        }

        return AllowOtherNonLatin;
    }

    /// <summary>
    /// Maps an original-region language tag to its Apple Music storefront country code and iTunes lang parameter.
    /// </summary>
    public static (string Storefront, string ItunesLang)? StorefrontForOriginalLanguage(string? rawLanguage)
    {
        if (string.IsNullOrWhiteSpace(rawLanguage))
        {
            return null;
        }

        var norm = rawLanguage.Trim().ToLowerInvariant();
        if (norm == "ja" || norm.StartsWith("ja-", StringComparison.Ordinal))
        {
            return ("jp", "ja_jp");
        }

        if (norm == "ko" || norm.StartsWith("ko-", StringComparison.Ordinal))
        {
            return ("kr", "ko_kr");
        }

        if (norm == "zh" || norm.StartsWith("zh-", StringComparison.Ordinal))
        {
            return norm.Contains("hant", StringComparison.Ordinal) || norm.EndsWith("-tw", StringComparison.Ordinal)
                ? ("tw", "zh_tw")
                : ("cn", "zh_cn");
        }

        if (norm == "en" || norm.StartsWith("en-", StringComparison.Ordinal))
        {
            return ("us", "en_us");
        }

        return null;
    }

    /// <summary>
    /// Checks whether the current account title should trigger original-region correction.
    /// When <see cref="RomajiOnly"/> is true, titles that already contain CJK/Kana/Hangul characters
    /// are skipped so only romanized/Latin titles are corrected.
    /// </summary>
    public bool ShouldCorrectTitle(string? title)
    {
        if (!RomajiOnly)
        {
            return true;
        }

        if (string.IsNullOrWhiteSpace(title))
        {
            return false;
        }

        return !ContainsCjkKanaOrHangul(title);
    }

    /// <summary>
    /// Checks whether an already-resolved or cached alias is allowed to be displayed.
    /// </summary>
    public bool IsAliasAllowed(string? language, string? title, string? artist)
    {
        if (!string.IsNullOrWhiteSpace(language))
        {
            return IsLanguageAllowed(language);
        }

        var combined = $"{title ?? string.Empty} {artist ?? string.Empty}".Trim();
        if (combined.Length == 0)
        {
            return false;
        }

        if (ContainsHangul(combined))
        {
            return AllowKorean;
        }

        if (ContainsKana(combined))
        {
            return AllowJapanese;
        }

        if (ContainsHan(combined))
        {
            return AllowJapanese || AllowChinese;
        }

        if (ContainsLatinLetter(combined) && !ContainsNonLatinLetter(combined))
        {
            return AllowEnglish;
        }

        return AllowOtherNonLatin;
    }

    public static bool IsEnglishLanguage(string? rawLanguage)
    {
        if (string.IsNullOrWhiteSpace(rawLanguage))
        {
            return false;
        }

        var norm = rawLanguage.Trim().ToLowerInvariant();
        return norm == "en" || norm.StartsWith("en-", StringComparison.Ordinal);
    }

    public static bool IsJapaneseLanguage(string? rawLanguage)
    {
        if (string.IsNullOrWhiteSpace(rawLanguage))
        {
            return false;
        }

        var norm = rawLanguage.Trim().ToLowerInvariant();
        return norm == "ja" || norm.StartsWith("ja-", StringComparison.Ordinal);
    }

    public static bool IsJapaneseIsrc(string? isrc)
    {
        if (string.IsNullOrWhiteSpace(isrc))
        {
            return false;
        }

        var trimmed = isrc.Trim();
        return trimmed.Length >= 2 && trimmed.AsSpan(0, 2).Equals("JP", StringComparison.OrdinalIgnoreCase);
    }

    public static bool IsJapaneseGenre(string? genre)
    {
        if (string.IsNullOrWhiteSpace(genre))
        {
            return false;
        }

        var norm = genre.Trim().ToLowerInvariant();
        return ContainsAnyMarker(
            norm,
            "j-pop", "j-rock", "japanese", "anime", "アニメ", "enka", "kayokyoku", "歌謡曲",
            "日本", "日语", "日語", "动漫", "動漫", "动画", "動畫", "演歌");
    }

    public static bool IsKoreanGenre(string? genre)
    {
        if (string.IsNullOrWhiteSpace(genre))
        {
            return false;
        }

        var norm = genre.Trim().ToLowerInvariant();
        return ContainsAnyMarker(
            norm,
            "k-pop", "k-rock", "k-indie", "k-hip-hop", "korean",
            "韩国", "韓國", "韩语", "韓語");
    }

    public static bool IsChineseGenre(string? genre)
    {
        if (string.IsNullOrWhiteSpace(genre))
        {
            return false;
        }

        var norm = genre.Trim().ToLowerInvariant();
        return ContainsAnyMarker(
            norm,
            "mandopop", "cantopop", "cantopop/hk-pop", "c-pop", "tai-pop", "chinese",
            "国语", "國語", "华语", "華語", "粤语", "粵語",
            "中文", "香港", "台湾", "台灣", "中国", "中國",
            "hong kong", "taiwan");
    }

    public static bool IsChineseOrKoreanGenre(string? genre) => IsKoreanGenre(genre) || IsChineseGenre(genre);

    public static bool IsOtherRegionalGenre(string? genre)
    {
        if (string.IsNullOrWhiteSpace(genre))
        {
            return false;
        }

        var norm = genre.Trim().ToLowerInvariant();
        foreach (var marker in OtherRegionalGenreMarkers)
        {
            if (norm.Contains(marker, StringComparison.Ordinal))
            {
                return true;
            }
        }

        return false;
    }

    public static bool IsWesternIsrc(string? isrc)
    {
        if (string.IsNullOrWhiteSpace(isrc))
        {
            return false;
        }

        var trimmed = isrc.Trim();
        if (trimmed.Length < 2)
        {
            return false;
        }

        return WesternIsrcCountries.Contains(trimmed[..2]);
    }

    public static bool IsCjkOrAsianGenre(string? genre)
    {
        if (string.IsNullOrWhiteSpace(genre))
        {
            return false;
        }

        var norm = genre.Trim().ToLowerInvariant();
        foreach (var marker in CjkOrAsianGenreMarkers)
        {
            if (norm.Contains(marker, StringComparison.Ordinal))
            {
                return true;
            }
        }

        return false;
    }

    public static bool ContainsForeignNameMiddot(string? text)
    {
        if (string.IsNullOrEmpty(text))
        {
            return false;
        }

        return text.IndexOf('\u00b7') >= 0 || text.IndexOf('\u2022') >= 0 || text.IndexOf('\u30fb') >= 0;
    }

    public static bool IsWesternRestorationAlias(
        string? aliasTitle,
        string? aliasArtist,
        string? localizedTitle,
        string? localizedArtist)
    {
        if (ContainsKana(localizedTitle) || ContainsHangul(localizedTitle)
            || ContainsKana(localizedArtist) || ContainsHangul(localizedArtist))
        {
            return false;
        }

        var artistRestored = ContainsHan(localizedArtist)
                             && !string.IsNullOrWhiteSpace(aliasArtist)
                             && !ContainsCjkKanaOrHangul(aliasArtist)
                             && ContainsLatinLetter(aliasArtist);

        var titleRestored = ContainsHan(localizedTitle)
                            && !string.IsNullOrWhiteSpace(aliasTitle)
                            && !ContainsCjkKanaOrHangul(aliasTitle)
                            && ContainsLatinLetter(aliasTitle);

        return artistRestored || titleRestored;
    }

    /// <summary>
    /// Detects Apple Music international-ID ja-JP responses that fall back to a pure-Latin English title
    /// (e.g. "Princess Mononoke (Original Soundtrack)") when replacing a Han-only localized title.
    /// </summary>
    public static bool IsSuspiciousJapaneseLatinFallback(
        string? language,
        string? aliasTitle,
        string? rawLocalizedTitle)
    {
        if (!IsJapaneseLanguage(language))
        {
            return false;
        }

        if (string.IsNullOrWhiteSpace(rawLocalizedTitle))
        {
            return false;
        }

        if (!ContainsHan(rawLocalizedTitle) || ContainsKana(rawLocalizedTitle))
        {
            return false;
        }

        if (string.IsNullOrWhiteSpace(aliasTitle))
        {
            return false;
        }

        return ContainsLatinLetter(aliasTitle) && !ContainsCjkKanaOrHangul(aliasTitle);
    }

    /// <summary>
    /// Detects an en-US / English alias conflicting with a known non-English original region language.
    /// </summary>
    public static bool IsConflictingEnglishAliasForKnownLanguage(
        string? aliasLanguage,
        string? knownNonEnglishLanguage)
    {
        if (!IsEnglishLanguage(aliasLanguage))
        {
            return false;
        }

        if (string.IsNullOrWhiteSpace(knownNonEnglishLanguage))
        {
            return false;
        }

        return !IsEnglishLanguage(knownNonEnglishLanguage);
    }

    /// <summary>
    /// Accepts ja-JP song aliases where the localized artist is pure Latin (e.g. "ZUTOMAYO"),
    /// the candidate artist contains Japanese Kana/Han (e.g. "ずっと真夜中でいいのに。"),
    /// and the song title matches after ignoring case and punctuation.
    /// </summary>
    public static bool IsConfidentJapaneseArtistRestoreAlias(
        string? aliasTitle,
        string? aliasArtist,
        string? localizedTitle,
        string? localizedArtist)
    {
        if (aliasArtist is null || localizedArtist is null || aliasTitle is null || localizedTitle is null)
        {
            return false;
        }

        if (ContainsHangul(aliasArtist) || ContainsHangul(aliasTitle))
        {
            return false;
        }

        if (ContainsCjkKanaOrHangul(localizedArtist) || !ContainsLatinLetter(localizedArtist))
        {
            return false;
        }

        if (!ContainsKana(aliasArtist) && !ContainsHan(aliasArtist))
        {
            return false;
        }

        var normAlias = NormalizeAsciiAlphaNum(aliasTitle);
        var normLoc = NormalizeAsciiAlphaNum(localizedTitle);
        return normAlias.Length > 0 && normLoc.Length > 0 && normAlias == normLoc;
    }

    public static bool IsConfidentEnglishSongAlias(
        string? aliasTitle,
        string? aliasArtist,
        string? aliasAlbum,
        string? localizedTitle,
        string? localizedArtist)
    {
        _ = aliasAlbum;
        if (ContainsKana(localizedTitle) || ContainsHangul(localizedTitle)
            || ContainsKana(localizedArtist) || ContainsHangul(localizedArtist))
        {
            return false;
        }

        if (IsWesternRestorationAlias(aliasTitle, aliasArtist, localizedTitle, localizedArtist))
        {
            return true;
        }

        if (!ContainsCjkKanaOrHangul(localizedTitle)
            && !ContainsCjkKanaOrHangul(localizedArtist)
            && !string.IsNullOrWhiteSpace(aliasTitle)
            && !ContainsCjkKanaOrHangul(aliasTitle)
            && (string.IsNullOrWhiteSpace(aliasArtist) || !ContainsCjkKanaOrHangul(aliasArtist)))
        {
            return IsCompatibleEnglishText(aliasTitle, localizedTitle)
                   && IsCompatibleEnglishArtist(aliasArtist, localizedArtist);
        }

        return false;
    }

    public bool ShouldProbeEnglishCandidate(
        string? title,
        string? artist,
        string? genre,
        bool isAlbumWesternCandidate)
    {
        if (!AllowEnglish)
        {
            return false;
        }

        if (ContainsKana(title) || ContainsHangul(title)
            || ContainsKana(artist) || ContainsHangul(artist))
        {
            return false;
        }

        if (IsCjkOrAsianGenre(genre))
        {
            return false;
        }

        if (isAlbumWesternCandidate)
        {
            return true;
        }

        if (!string.IsNullOrWhiteSpace(artist))
        {
            if (ContainsHan(artist)
                && (ContainsForeignNameMiddot(artist) || artist.Contains("乐队", StringComparison.Ordinal) || artist.Contains("樂隊", StringComparison.Ordinal)))
            {
                return true;
            }

            if (ContainsLatinLetter(artist) && !ContainsCjkKanaOrHangul(artist))
            {
                return true;
            }
        }

        return !string.IsNullOrWhiteSpace(genre);
    }

    public bool ShouldProbeJapaneseHanCandidate(
        string? title,
        string? artist,
        string? genre,
        bool isJapaneseContext)
    {
        if (!AllowJapanese || !RestoreJapaneseHanTitles)
        {
            return false;
        }

        if (ContainsHangul(title) || ContainsHangul(artist))
        {
            return false;
        }

        if (!ContainsHan(title) || ContainsKana(title))
        {
            return false;
        }

        if (isJapaneseContext || ContainsKana(artist) || IsJapaneseGenre(genre))
        {
            return true;
        }

        return !IsChineseOrKoreanGenre(genre);
    }

    /// <summary>
    /// Detects conflicting East Asian / regional evidence between genres and ISRCs
    /// (ported from AM++ v1.7.6-beta AppleOriginalMetadataPolicy.hasConflictingRegionalEvidence).
    /// </summary>
    public static bool HasConflictingRegionalEvidence(IEnumerable<string>? genres, IEnumerable<string>? isrcs)
    {
        var eastAsianLangs = new HashSet<string>(StringComparer.Ordinal);
        if (genres is not null)
        {
            foreach (var raw in genres)
            {
                if (string.IsNullOrWhiteSpace(raw))
                {
                    continue;
                }

                foreach (var part in raw.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
                {
                    if (IsOtherRegionalGenre(part))
                    {
                        return true;
                    }

                    if (IsJapaneseGenre(part))
                    {
                        eastAsianLangs.Add("ja-JP");
                    }

                    if (IsKoreanGenre(part))
                    {
                        eastAsianLangs.Add("ko-KR");
                    }

                    if (IsChineseGenre(part))
                    {
                        eastAsianLangs.Add("zh-Hans-CN");
                    }
                }
            }
        }

        if (isrcs is not null)
        {
            foreach (var raw in isrcs)
            {
                if (string.IsNullOrWhiteSpace(raw))
                {
                    continue;
                }

                var trimmed = raw.Trim();
                if (trimmed.Length < 2)
                {
                    continue;
                }

                var country = trimmed[..2].ToUpperInvariant();
                if (country == "JP")
                {
                    eastAsianLangs.Add("ja-JP");
                }
                else if (country == "KR")
                {
                    eastAsianLangs.Add("ko-KR");
                }
                else if (country is "CN" or "HK" or "MO" or "TW")
                {
                    eastAsianLangs.Add("zh-Hans-CN");
                }
            }
        }

        return eastAsianLangs.Count > 1;
    }

    public string? InferOriginalLanguage(IEnumerable<string>? genres, IEnumerable<string>? isrcs)
    {
        var genreList = genres?.ToList();
        var isrcList = isrcs?.ToList();

        if (HasConflictingRegionalEvidence(genreList, isrcList))
        {
            return null;
        }

        var anyAsianGenre = false;
        if (genreList is not null)
        {
            foreach (var raw in genreList)
            {
                if (string.IsNullOrWhiteSpace(raw))
                {
                    continue;
                }

                foreach (var g in raw.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
                {
                    if (IsJapaneseGenre(g))
                    {
                        return AllowJapanese ? "ja-JP" : null;
                    }

                    if (IsKoreanGenre(g))
                    {
                        return AllowKorean ? "ko-KR" : null;
                    }

                    if (IsChineseGenre(g))
                    {
                        return AllowChinese ? "zh-Hans-CN" : null;
                    }

                    if (IsCjkOrAsianGenre(g))
                    {
                        anyAsianGenre = true;
                    }
                }
            }
        }

        if (isrcList is not null)
        {
            foreach (var raw in isrcList)
            {
                if (string.IsNullOrWhiteSpace(raw))
                {
                    continue;
                }

                var trimmed = raw.Trim();
                if (trimmed.Length < 2)
                {
                    continue;
                }

                var country = trimmed[..2].ToUpperInvariant();
                if (country == "JP")
                {
                    return AllowJapanese ? "ja-JP" : null;
                }

                if (country == "KR")
                {
                    return AllowKorean ? "ko-KR" : null;
                }

                if (country is "CN" or "HK" or "MO" or "TW")
                {
                    return AllowChinese ? "zh-Hans-CN" : null;
                }

                if (!anyAsianGenre && IsWesternIsrc(trimmed))
                {
                    return AllowEnglish ? "en-US" : null;
                }
            }
        }

        return null;
    }

    public string? InferAlbumOriginalLanguage(IEnumerable<string>? genres, string? title, string? artist)
    {
        var genreList = genres?.ToList();
        var byGenre = InferOriginalLanguage(genreList, null);
        if (byGenre is not null)
        {
            return byGenre;
        }

        if (AllowJapanese
            && !ContainsHangul(title)
            && !ContainsHangul(artist)
            && (ContainsKana(title) || ContainsKana(artist)))
        {
            return "ja-JP";
        }

        if (genreList is not null && genreList.Any(IsCjkOrAsianGenre))
        {
            return null;
        }

        if (!AllowEnglish)
        {
            return null;
        }

        if (ContainsKana(title) || ContainsHangul(title)
            || ContainsKana(artist) || ContainsHangul(artist))
        {
            return null;
        }

        var chineseWesternArtist = !string.IsNullOrWhiteSpace(artist)
                                   && ContainsHan(artist)
                                   && (ContainsForeignNameMiddot(artist) || artist.Contains("乐队", StringComparison.Ordinal) || artist.Contains("樂隊", StringComparison.Ordinal));
        var chineseTitleLatinArtist = ContainsHan(title)
                                      && !string.IsNullOrWhiteSpace(artist)
                                      && ContainsLatinLetter(artist)
                                      && !ContainsCjkKanaOrHangul(artist);
        if (chineseWesternArtist || chineseTitleLatinArtist)
        {
            return "en-US";
        }

        return null;
    }

    public static bool ContainsLatinLetter(string? text)
    {
        if (string.IsNullOrEmpty(text))
        {
            return false;
        }

        foreach (var rune in text.EnumerateRunes())
        {
            if (Rune.IsLetter(rune) && IsLatinRune(rune))
            {
                return true;
            }
        }

        return false;
    }

    public static bool ContainsNonLatinLetter(string? text)
    {
        if (string.IsNullOrEmpty(text))
        {
            return false;
        }

        foreach (var rune in text.EnumerateRunes())
        {
            if (Rune.IsLetter(rune) && !IsLatinRune(rune))
            {
                return true;
            }
        }

        return false;
    }

    public static bool ContainsCjkKanaOrHangul(string? text)
    {
        if (string.IsNullOrEmpty(text))
        {
            return false;
        }

        foreach (var c in text)
        {
            if (IsKanaChar(c) || IsHanChar(c) || IsHangulChar(c))
            {
                return true;
            }
        }

        return false;
    }

    public static bool ContainsKana(string? text)
    {
        if (string.IsNullOrEmpty(text))
        {
            return false;
        }

        foreach (var c in text)
        {
            if (IsKanaChar(c))
            {
                return true;
            }
        }

        return false;
    }

    public static bool ContainsHangul(string? text)
    {
        if (string.IsNullOrEmpty(text))
        {
            return false;
        }

        foreach (var c in text)
        {
            if (IsHangulChar(c))
            {
                return true;
            }
        }

        return false;
    }

    public static bool ContainsHan(string? text)
    {
        if (string.IsNullOrEmpty(text))
        {
            return false;
        }

        foreach (var c in text)
        {
            if (IsHanChar(c))
            {
                return true;
            }
        }

        return false;
    }

    private static bool IsLatinRune(Rune rune)
    {
        var v = rune.Value;
        return (v >= 0x0041 && v <= 0x007A)
               || (v >= 0x00C0 && v <= 0x024F)
               || (v >= 0x1E00 && v <= 0x1EFF)
               || (v >= 0x2C60 && v <= 0x2C7F)
               || (v >= 0xA720 && v <= 0xA7FF);
    }

    private static bool IsKanaChar(char c) =>
        (c >= '\u3040' && c <= '\u30ff') || (c >= '\uff65' && c <= '\uff9f');

    private static bool IsHanChar(char c) =>
        (c >= '\u3400' && c <= '\u4dbf') || (c >= '\u4e00' && c <= '\u9fff');

    private static bool IsHangulChar(char c) =>
        (c >= '\uac00' && c <= '\ud7af')
        || (c >= '\u1100' && c <= '\u11ff')
        || (c >= '\u3130' && c <= '\u318f');

    private static bool ContainsAnyMarker(string normalized, params string[] markers)
    {
        foreach (var marker in markers)
        {
            if (normalized.Contains(marker, StringComparison.Ordinal))
            {
                return true;
            }
        }

        return false;
    }

    private static string NormalizeAsciiAlphaNum(string? text)
    {
        if (string.IsNullOrEmpty(text))
        {
            return string.Empty;
        }

        var sb = new StringBuilder(text.Length);
        foreach (var c in text)
        {
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            {
                sb.Append(c);
            }
            else if (c >= 'A' && c <= 'Z')
            {
                sb.Append((char)(c + ('a' - 'A')));
            }
        }

        return sb.ToString();
    }

    private static bool IsCompatibleEnglishText(string? a, string? b)
    {
        var na = NormalizeEnglishComparable(a);
        var nb = NormalizeEnglishComparable(b);
        return na.Length > 0 && nb.Length > 0
               && (na == nb || na.StartsWith(nb, StringComparison.Ordinal) || nb.StartsWith(na, StringComparison.Ordinal));
    }

    private static bool IsCompatibleEnglishArtist(string? a, string? b)
    {
        if (string.IsNullOrWhiteSpace(a) || string.IsNullOrWhiteSpace(b))
        {
            return true;
        }

        var na = NormalizeEnglishComparable(a);
        var nb = NormalizeEnglishComparable(b);
        if (na.Length == 0 || nb.Length == 0)
        {
            return true;
        }

        return na == nb
               || na.StartsWith(nb, StringComparison.Ordinal)
               || nb.StartsWith(na, StringComparison.Ordinal)
               || (Math.Min(na.Length, nb.Length) >= 3
                   && (na.Contains(nb, StringComparison.Ordinal) || nb.Contains(na, StringComparison.Ordinal)));
    }

    private static string NormalizeEnglishComparable(string? value)
    {
        if (string.IsNullOrEmpty(value))
        {
            return string.Empty;
        }

        var lower = value.Trim().ToLowerInvariant().Replace('$', 's');
        var sb = new StringBuilder(lower.Length);
        foreach (var rune in lower.EnumerateRunes())
        {
            if (Rune.IsLetterOrDigit(rune))
            {
                sb.Append(rune.ToString());
            }
        }

        return sb.ToString();
    }

    public static ScopeConfig Load(string dataDirectory)
    {
        try
        {
            var path = Path.Combine(dataDirectory, FileName);
            if (!File.Exists(path))
            {
                return Defaults();
            }

            var json = File.ReadAllText(path, Encoding.UTF8);
            return JsonSerializer.Deserialize<ScopeConfig>(json, JsonOptions) ?? Defaults();
        }
        catch
        {
            return Defaults();
        }
    }

    public static void Save(string dataDirectory, ScopeConfig config)
    {
        Directory.CreateDirectory(dataDirectory);
        var path = Path.Combine(dataDirectory, FileName);
        var temp = path + ".tmp";
        var json = JsonSerializer.Serialize(config, JsonOptions);
        File.WriteAllText(temp, json, Encoding.UTF8);
        File.Move(temp, path, overwrite: true);
    }
}
