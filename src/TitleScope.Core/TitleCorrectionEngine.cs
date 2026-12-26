using System.Collections.Concurrent;

namespace TitleScope.Core;

/// <summary>
/// Orchestrates SMTC track normalization, cache lookup, policy evaluation, and original-region resolution.
/// </summary>
public sealed class TitleCorrectionEngine
{
    private sealed record NegativeEntry(CorrectionStatus Status, string Reason, DateTimeOffset ExpiresAtUtc);

    private static readonly TimeSpan DeterministicMissTtl = TimeSpan.FromHours(24);
    private static readonly TimeSpan TransientFailureTtl = TimeSpan.FromSeconds(5);

    private readonly IAppleCatalogResolver _resolver;
    private readonly TitleCorrectionCache _cache;
    private readonly ConcurrentDictionary<string, Task<CorrectionResult>> _inFlight = new(StringComparer.Ordinal);
    private readonly ConcurrentDictionary<string, NegativeEntry> _negativeCache = new(StringComparer.Ordinal);
    private volatile ScopeConfig _config;

    public TitleCorrectionEngine(
        ScopeConfig config,
        TitleCorrectionCache cache,
        IAppleCatalogResolver resolver)
    {
        _config = config;
        _cache = cache;
        _resolver = resolver;
    }

    public ScopeConfig Config => _config;
    public TitleCorrectionCache Cache => _cache;

    public void ClearNegativeCache() => _negativeCache.Clear();

    public void UpdateConfig(ScopeConfig newConfig)
    {
        _config = newConfig;
        _negativeCache.Clear();
        if (newConfig.FilterCachedAliases)
        {
            _cache.PruneDisallowed(newConfig);
        }
    }

    public Task<CorrectionResult> ResolveAsync(RawSmtcTrack rawTrack, CancellationToken cancellationToken = default)
    {
        var config = _config;
        var normalized = AppleMusicSmtcNormalizer.Normalize(rawTrack, config.NormalizeAppleMusicArtistField);
        if (normalized.IsEmpty)
        {
            return Task.FromResult(Unchanged(normalized, CorrectionStatus.Unchanged, "Empty track metadata"));
        }

        var cacheKey = AppleMusicSmtcNormalizer.BuildTrackCacheKey(normalized);

        if (_cache.TryGetTrack(cacheKey, out var cached) && cached is not null)
        {
            if (IsAliasAcceptable(cached, normalized, config, out var rejectReason))
            {
                return Task.FromResult(new CorrectionResult(
                    normalized,
                    string.IsNullOrWhiteSpace(cached.Title) ? normalized.Title : cached.Title,
                    string.IsNullOrWhiteSpace(cached.Artist) ? normalized.Artist : cached.Artist,
                    string.IsNullOrWhiteSpace(cached.AlbumTitle) ? normalized.AlbumTitle : cached.AlbumTitle,
                    CorrectionStatus.CacheHit,
                    cached.Language,
                    cached.TrackId,
                    cached.Isrc,
                    "Cached alias"));
            }

            if (config.FilterCachedAliases)
            {
                _cache.RemoveTrack(cacheKey);
            }
            else
            {
                return Task.FromResult(Unchanged(normalized, CorrectionStatus.FilteredOut, rejectReason));
            }
        }

        if (_negativeCache.TryGetValue(cacheKey, out var neg))
        {
            if (DateTimeOffset.UtcNow < neg.ExpiresAtUtc)
            {
                return Task.FromResult(Unchanged(normalized, neg.Status, $"NegativeCache: {neg.Reason}"));
            }

            _negativeCache.TryRemove(cacheKey, out _);
        }

        // Deduplicate concurrent resolutions for the same track.
        var task = _inFlight.GetOrAdd(cacheKey, _ => ResolveInternalAsync(normalized, cacheKey, config, cancellationToken));
        task.ContinueWith(_ => _inFlight.TryRemove(cacheKey, out var _), TaskScheduler.Default);
        return task;
    }

    private async Task<CorrectionResult> ResolveInternalAsync(
        RawSmtcTrack normalized,
        string cacheKey,
        ScopeConfig config,
        CancellationToken cancellationToken)
    {
        var primaryGenre = normalized.Genres.FirstOrDefault();
        var knownArtistLang = _cache.GetArtistLanguage(normalized.Artist);
        var isJapaneseContext = ScopeConfig.IsJapaneseLanguage(knownArtistLang)
                                || ScopeConfig.ContainsKana(normalized.Title)
                                || ScopeConfig.ContainsKana(normalized.Artist)
                                || ScopeConfig.ContainsKana(normalized.AlbumTitle)
                                || normalized.Genres.Any(ScopeConfig.IsJapaneseGenre);

        // Allow probing when a Japanese track (e.g. Kana title "イエスタデイ") has a Chinese-localized
        // Han artist name (e.g. "Official胡子男dism" -> "Official髭男dism", "宇多田光" -> "宇多田ヒカル").
        var shouldProbeJapaneseHanArtist = config.AllowJapanese
                                           && config.RestoreJapaneseHanTitles
                                           && ScopeConfig.ContainsHan(normalized.Artist)
                                           && !ScopeConfig.ContainsKana(normalized.Artist)
                                           && !ScopeConfig.ContainsHangul(normalized.Artist)
                                           && isJapaneseContext;

        // Quick pre-filter: check whether the incoming title/artist is eligible for probing at all.
        var shouldProbe = config.ShouldCorrectTitle(normalized.Title)
                          || config.ShouldProbeEnglishCandidate(normalized.Title, normalized.Artist, primaryGenre, false)
                          || config.ShouldProbeJapaneseHanCandidate(normalized.Title, normalized.Artist, primaryGenre, isJapaneseContext)
                          || shouldProbeJapaneseHanArtist
                          || (!string.IsNullOrWhiteSpace(normalized.Artist)
                              && config.ShouldCorrectTitle(normalized.Artist));

        if (!shouldProbe)
        {
            return RecordNegative(normalized, cacheKey, CorrectionStatus.SkippedByPolicy, "Skipped by RomajiOnly / language policy", isTransient: false);
        }

        CatalogSongInfo? accountSong;
        try
        {
            accountSong = await _resolver.FindAccountCatalogSongAsync(normalized, config, cancellationToken).ConfigureAwait(false);
        }
        catch (OperationCanceledException)
        {
            throw;
        }
        catch (Exception ex)
        {
            return RecordNegative(normalized, cacheKey, CorrectionStatus.NotFound, $"Lookup error: {ex.Message}", isTransient: true);
        }

        if (accountSong is null)
        {
            return RecordNegative(normalized, cacheKey, CorrectionStatus.NotFound, "Not found in account storefront catalog", isTransient: true);
        }

        var mergedGenres = normalized.Genres.Count > 0
            ? normalized.Genres.Concat(accountSong.Genres).Distinct(StringComparer.OrdinalIgnoreCase).ToList()
            : accountSong.Genres.ToList();
        var isrcs = string.IsNullOrWhiteSpace(accountSong.Isrc) ? null : new[] { accountSong.Isrc };

        var targetLanguage = DetermineTargetLanguage(normalized, accountSong, mergedGenres, isrcs, knownArtistLang, config);
        if (string.IsNullOrWhiteSpace(targetLanguage))
        {
            return RecordNegative(normalized, cacheKey, CorrectionStatus.SkippedByPolicy, "No allowed target original language inferred", isTransient: false);
        }

        if (!config.IsLanguageAllowed(targetLanguage))
        {
            return RecordNegative(normalized, cacheKey, CorrectionStatus.FilteredOut, $"Language {targetLanguage} disabled by whitelist", isTransient: false);
        }

        // Prevent Western en-US resolution for a known non-English artist (e.g. confirmed ja-JP).
        if (ScopeConfig.IsConflictingEnglishAliasForKnownLanguage(targetLanguage, knownArtistLang))
        {
            return RecordNegative(normalized, cacheKey, CorrectionStatus.FilteredOut, $"Blocked en-US conflict for known {knownArtistLang} artist", isTransient: false);
        }

        var localizedSong = await _resolver.FetchLocalizedSongAsync(accountSong, targetLanguage, config, cancellationToken)
            .ConfigureAwait(false);
        if (localizedSong is null)
        {
            return RecordNegative(normalized, cacheKey, CorrectionStatus.NotFound, $"No localized entry in {targetLanguage}", isTransient: true);
        }

        var alias = new ResolvedTrackAlias(
            targetLanguage,
            localizedSong.Title,
            localizedSong.Artist,
            localizedSong.AlbumTitle,
            localizedSong.TrackId,
            localizedSong.Isrc ?? accountSong.Isrc,
            DateTimeOffset.UtcNow);

        if (!IsAliasAcceptable(alias, normalized, config, out var reason))
        {
            return RecordNegative(normalized, cacheKey, CorrectionStatus.FilteredOut, reason, isTransient: false);
        }

        _negativeCache.TryRemove(cacheKey, out _);
        _cache.PutTrack(cacheKey, alias);
        _cache.RememberArtistLanguage(normalized.Artist, targetLanguage);
        _cache.RememberArtistLanguage(alias.Artist, targetLanguage);

        return new CorrectionResult(
            normalized,
            string.IsNullOrWhiteSpace(alias.Title) ? normalized.Title : alias.Title,
            string.IsNullOrWhiteSpace(alias.Artist) ? normalized.Artist : alias.Artist,
            string.IsNullOrWhiteSpace(alias.AlbumTitle) ? normalized.AlbumTitle : alias.AlbumTitle,
            CorrectionStatus.Resolved,
            targetLanguage,
            alias.TrackId,
            alias.Isrc,
            $"Resolved via {targetLanguage}");
    }

    private CorrectionResult RecordNegative(
        RawSmtcTrack normalized,
        string cacheKey,
        CorrectionStatus status,
        string reason,
        bool isTransient)
    {
        var ttl = isTransient ? TransientFailureTtl : DeterministicMissTtl;
        _negativeCache[cacheKey] = new NegativeEntry(status, reason, DateTimeOffset.UtcNow + ttl);
        return Unchanged(normalized, status, reason);
    }

    private static string? DetermineTargetLanguage(
        RawSmtcTrack normalized,
        CatalogSongInfo accountSong,
        IReadOnlyList<string> genres,
        IReadOnlyList<string>? isrcs,
        string? knownArtistLang,
        ScopeConfig config)
    {
        // 0. If genres & ISRC explicitly conflict (e.g. J-Pop + KR ISRC or Latin/Thai/Britpop genre), do not guess.
        if (ScopeConfig.HasConflictingRegionalEvidence(genres, isrcs))
        {
            return null;
        }

        // 1. Direct inference from genres & ISRC (matches ScopeConfig.inferOriginalLanguage).
        var inferred = config.InferOriginalLanguage(genres, isrcs);
        if (!string.IsNullOrWhiteSpace(inferred))
        {
            return inferred;
        }

        // 2. Confirmed artist language cache.
        if (!string.IsNullOrWhiteSpace(knownArtistLang) && config.IsLanguageAllowed(knownArtistLang))
        {
            return knownArtistLang;
        }

        // 3. Album / artist heuristic inference (only guesses en-US for explicit Western markers like middot/乐队 or Han title + Latin artist).
        var albumInferred = config.InferAlbumOriginalLanguage(genres, normalized.Title, normalized.Artist);
        if (!string.IsNullOrWhiteSpace(albumInferred))
        {
            return albumInferred;
        }

        // 4. Fallback for pure-Latin romaji tracks when ISRC wasn't available (e.g. web API disabled):
        // If Japanese is allowed and no explicit Chinese/Korean genre is present, probe ja-JP first
        // (avoids misclassifying Japanese bands with Chinese names like "Tabun Kaze - 鱼韵" as en-US).
        if (config.AllowJapanese
            && !ScopeConfig.ContainsCjkKanaOrHangul(accountSong.Title)
            && !genres.Any(ScopeConfig.IsChineseOrKoreanGenre))
        {
            return "ja-JP";
        }

        return null;
    }

    private bool IsAliasAcceptable(
        ResolvedTrackAlias alias,
        RawSmtcTrack normalized,
        ScopeConfig config,
        out string reason)
    {
        if (!config.IsAliasAllowed(alias.Language, alias.Title, alias.Artist))
        {
            reason = $"Alias language {alias.Language} disallowed";
            return false;
        }

        var knownArtistLang = _cache.GetArtistLanguage(normalized.Artist);
        if (ScopeConfig.IsConflictingEnglishAliasForKnownLanguage(alias.Language, knownArtistLang))
        {
            reason = $"Conflicting en-US alias for known {knownArtistLang} artist";
            return false;
        }

        if (ScopeConfig.IsSuspiciousJapaneseLatinFallback(alias.Language, alias.Title, normalized.Title))
        {
            reason = "Rejected suspicious ja-JP pure-Latin fallback for Han title";
            return false;
        }

        if (ScopeConfig.IsEnglishLanguage(alias.Language))
        {
            if (!ScopeConfig.IsConfidentEnglishSongAlias(
                    alias.Title, alias.Artist, alias.AlbumTitle, normalized.Title, normalized.Artist))
            {
                reason = "English alias failed confidence check";
                return false;
            }
        }
        else if (ScopeConfig.IsJapaneseLanguage(alias.Language))
        {
            // For ja-JP: accept if title or artist actually restores Kana/Han, or passes Japanese artist restore check.
            var hasJapaneseScript = ScopeConfig.ContainsKana(alias.Title)
                                    || ScopeConfig.ContainsKana(alias.Artist)
                                    || ScopeConfig.ContainsHan(alias.Title)
                                    || ScopeConfig.ContainsHan(alias.Artist);
            var confidentArtistRestore = ScopeConfig.IsConfidentJapaneseArtistRestoreAlias(
                alias.Title, alias.Artist, normalized.Title, normalized.Artist);

            if (!hasJapaneseScript && !confidentArtistRestore)
            {
                reason = "ja-JP alias contains no Japanese script improvement";
                return false;
            }
        }

        reason = string.Empty;
        return true;
    }

    private static CorrectionResult Unchanged(RawSmtcTrack normalized, CorrectionStatus status, string reason) =>
        new(normalized, normalized.Title, normalized.Artist, normalized.AlbumTitle, status, Reason: reason);
}
