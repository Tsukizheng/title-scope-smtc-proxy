using System.Net;
using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace TitleScope.Core;

public sealed record CatalogSongInfo(
    string TrackId,
    string Title,
    string Artist,
    string AlbumTitle,
    IReadOnlyList<string> Genres,
    string? Isrc,
    long? TrackTimeMillis
);

public interface IAppleCatalogResolver
{
    Task<CatalogSongInfo?> FindAccountCatalogSongAsync(
        RawSmtcTrack track,
        ScopeConfig config,
        CancellationToken cancellationToken = default);

    Task<CatalogSongInfo?> FetchLocalizedSongAsync(
        CatalogSongInfo accountSong,
        string targetLanguage,
        ScopeConfig config,
        CancellationToken cancellationToken = default);
}

/// <summary>
/// Resolves Apple Music catalog identities and original-region track names using
/// Apple Music's public web catalog API (preferred, includes ISRC & localized search)
/// with automatic fallback to public iTunes Search/Lookup APIs.
/// </summary>
public sealed partial class AppleCatalogResolver : IAppleCatalogResolver
{
    private readonly HttpClient _http;
    private readonly SemaphoreSlim _tokenLock = new(1, 1);
    private string? _cachedWebToken;
    private DateTimeOffset _tokenExpiresAt = DateTimeOffset.MinValue;
    private DateTimeOffset _tokenRetryAfter = DateTimeOffset.MinValue;

    public event Action<string>? DiagnosticLog;

    public AppleCatalogResolver(HttpClient? httpClient = null)
    {
        _http = httpClient ?? CreateDefaultHttpClient();
    }

    public static HttpClient CreateDefaultHttpClient()
    {
        var handler = new SocketsHttpHandler
        {
            UseProxy = true,
            AutomaticDecompression = DecompressionMethods.All,
            PooledConnectionLifetime = TimeSpan.FromMinutes(5)
        };
        var client = new HttpClient(handler)
        {
            Timeout = TimeSpan.FromSeconds(12)
        };
        client.DefaultRequestHeaders.UserAgent.ParseAdd(
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36");
        return client;
    }

    public async Task<CatalogSongInfo?> FindAccountCatalogSongAsync(
        RawSmtcTrack track,
        ScopeConfig config,
        CancellationToken cancellationToken = default)
    {
        var storefront = config.GetNormalizedStorefront();
        var (webLang, itunesLang) = DefaultLanguageForStorefront(storefront);

        var cleanTitle = StripParentheticalNoise(track.Title);
        var query = string.IsNullOrWhiteSpace(track.Artist)
            ? cleanTitle
            : $"{cleanTitle} {track.Artist}";

        // 1. Prefer Apple Music Web Catalog Search: exact localized titles + ISRC + full genres in one call.
        if (config.EnableAppleMusicWebCatalogApi)
        {
            var webCandidates = await SearchWebCatalogAsync(query, storefront, webLang, 10, cancellationToken)
                .ConfigureAwait(false);
            if (webCandidates.Count == 0 && !string.IsNullOrWhiteSpace(cleanTitle) && cleanTitle != query)
            {
                webCandidates = await SearchWebCatalogAsync(cleanTitle, storefront, webLang, 10, cancellationToken)
                    .ConfigureAwait(false);
            }

            var webBest = SelectBestCandidate(track, webCandidates, Log);
            if (webBest is not null)
            {
                Log($"[Catalog] Web API 命中: id={webBest.TrackId}, title=\"{webBest.Title}\", artist=\"{webBest.Artist}\", isrc={webBest.Isrc ?? "-"}");
                return webBest;
            }
        }

        // 2. Fallback to public iTunes Search API (try localized lang, then default, then title-only, then us, then jp).
        var candidates = await SearchItunesAsync(query, storefront, itunesLang, 10, cancellationToken).ConfigureAwait(false);
        if (candidates.Count == 0 && !string.IsNullOrWhiteSpace(itunesLang))
        {
            candidates = await SearchItunesAsync(query, storefront, null, 10, cancellationToken).ConfigureAwait(false);
        }

        if (candidates.Count == 0 && !string.IsNullOrWhiteSpace(cleanTitle) && cleanTitle != query)
        {
            candidates = await SearchItunesAsync(cleanTitle, storefront, itunesLang, 10, cancellationToken).ConfigureAwait(false);
        }

        if (candidates.Count == 0 && !string.Equals(storefront, "us", StringComparison.OrdinalIgnoreCase))
        {
            candidates = await SearchItunesAsync(query, "us", "en_us", 10, cancellationToken).ConfigureAwait(false);
        }

        if (candidates.Count == 0 && config.AllowJapanese && !string.Equals(storefront, "jp", StringComparison.OrdinalIgnoreCase))
        {
            candidates = await SearchItunesAsync(query, "jp", "ja_jp", 10, cancellationToken).ConfigureAwait(false);
            if (candidates.Count == 0 && !string.IsNullOrWhiteSpace(track.Artist) && track.Duration.HasValue)
            {
                // When romaji/English song title isn't indexed in JP iTunes, search artist's tracks and match by exact duration.
                candidates = await SearchItunesAsync(track.Artist, "jp", "ja_jp", 25, cancellationToken).ConfigureAwait(false);
            }
        }

        var best = SelectBestCandidate(track, candidates, Log);
        if (best is null)
        {
            Log($"[Catalog] 未找到匹配曲目: query=\"{query}\", storefront={storefront}, candidates={candidates.Count}");
            return null;
        }

        Log($"[Catalog] iTunes 命中: id={best.TrackId}, title=\"{best.Title}\", artist=\"{best.Artist}\"");

        if (config.EnableAppleMusicWebCatalogApi && string.IsNullOrWhiteSpace(best.Isrc))
        {
            var enriched = await TryFetchWebCatalogByIdAsync(storefront, best.TrackId, webLang, cancellationToken).ConfigureAwait(false);
            if (enriched is not null)
            {
                var mergedGenres = enriched.Genres.Count > 0 ? enriched.Genres : best.Genres;
                return best with
                {
                    Genres = mergedGenres,
                    Isrc = enriched.Isrc ?? best.Isrc,
                    TrackTimeMillis = enriched.TrackTimeMillis ?? best.TrackTimeMillis
                };
            }
        }

        return best;
    }

    public async Task<CatalogSongInfo?> FetchLocalizedSongAsync(
        CatalogSongInfo accountSong,
        string targetLanguage,
        ScopeConfig config,
        CancellationToken cancellationToken = default)
    {
        var mapping = ScopeConfig.StorefrontForOriginalLanguage(targetLanguage);
        if (mapping is null)
        {
            return null;
        }

        var (targetStorefront, itunesLang) = mapping.Value;
        CatalogSongInfo? result = null;

        if (config.EnableAppleMusicWebCatalogApi)
        {
            result = await TryFetchWebCatalogByIdAsync(targetStorefront, accountSong.TrackId, targetLanguage, cancellationToken)
                .ConfigureAwait(false);

            // If international track ID is missing in the original storefront or fell back to pure Latin
            // for a Japanese Han title (e.g. Ghibli soundtracks), retry via ISRC filter with multi-release disambiguation.
            if (!string.IsNullOrWhiteSpace(accountSong.Isrc)
                && (result is null
                    || ScopeConfig.IsSuspiciousJapaneseLatinFallback(targetLanguage, result.Title, accountSong.Title)))
            {
                var isrcCandidates = await TryFetchWebCatalogByIsrcAsync(targetStorefront, accountSong.Isrc, targetLanguage, cancellationToken)
                    .ConfigureAwait(false);
                var byIsrc = DisambiguateIsrcCandidates(accountSong, targetLanguage, isrcCandidates);
                if (byIsrc is not null)
                {
                    Log($"[Catalog] ISRC 多版本消歧命中 ({isrcCandidates.Count} 条候选): \"{byIsrc.Title}\" - \"{byIsrc.Artist}\" [{byIsrc.AlbumTitle}]");
                    result = byIsrc;
                }
            }

            // AM++ v1.7.6-beta global fallback: if original storefront 404s (e.g. overseas-only edition),
            // query the "us" storefront with ?l={targetLanguage} which often carries localized original metadata.
            if (result is null && !string.Equals(targetStorefront, "us", StringComparison.OrdinalIgnoreCase))
            {
                var usLocalized = await TryFetchWebCatalogByIdAsync("us", accountSong.TrackId, targetLanguage, cancellationToken)
                    .ConfigureAwait(false);
                if (usLocalized is not null
                    && !ScopeConfig.IsSuspiciousJapaneseLatinFallback(targetLanguage, usLocalized.Title, accountSong.Title))
                {
                    Log($"[Catalog] US 全球兜底命中 (l={targetLanguage}): \"{usLocalized.Title}\" - \"{usLocalized.Artist}\"");
                    result = usLocalized;
                }
            }
        }

        if (result is null)
        {
            result = await LookupItunesByIdAsync(accountSong.TrackId, targetStorefront, itunesLang, cancellationToken)
                .ConfigureAwait(false);
        }

        // Regional catalog IDs sometimes differ between storefronts (e.g. US vs JP editions of the same EP).
        // If ID, ISRC, and US global fallback returned nothing, search the target storefront directly and match by duration.
        if (result is null && !string.IsNullOrWhiteSpace(accountSong.Title))
        {
            var searchTerm = string.IsNullOrWhiteSpace(accountSong.Artist)
                ? accountSong.Title
                : $"{StripParentheticalNoise(accountSong.Title)} {accountSong.Artist}";
            var probeTrack = new RawSmtcTrack(
                accountSong.Title,
                accountSong.Artist,
                accountSong.AlbumTitle,
                accountSong.Artist,
                accountSong.Genres,
                accountSong.TrackTimeMillis.HasValue ? TimeSpan.FromMilliseconds(accountSong.TrackTimeMillis.Value) : null);

            List<CatalogSongInfo> targetCandidates = [];
            if (config.EnableAppleMusicWebCatalogApi)
            {
                targetCandidates = await SearchWebCatalogAsync(searchTerm, targetStorefront, targetLanguage, 8, cancellationToken)
                    .ConfigureAwait(false);
            }

            if (targetCandidates.Count == 0)
            {
                targetCandidates = await SearchItunesAsync(searchTerm, targetStorefront, itunesLang, 8, cancellationToken)
                    .ConfigureAwait(false);
            }

            result = SelectBestCandidate(probeTrack, targetCandidates, Log);
        }

        return result;
    }

    private async Task<List<CatalogSongInfo>> SearchWebCatalogAsync(
        string term,
        string storefront,
        string? language,
        int limit,
        CancellationToken cancellationToken)
    {
        var token = await GetPublicWebTokenAsync(cancellationToken).ConfigureAwait(false);
        if (string.IsNullOrWhiteSpace(token))
        {
            return [];
        }

        var url = $"https://amp-api.music.apple.com/v1/catalog/{Uri.EscapeDataString(storefront)}/search?term={Uri.EscapeDataString(term)}&types=songs&limit={limit}";
        if (!string.IsNullOrWhiteSpace(language))
        {
            url += $"&l={Uri.EscapeDataString(language)}";
        }

        try
        {
            using var req = new HttpRequestMessage(HttpMethod.Get, url);
            req.Headers.Authorization = new AuthenticationHeaderValue("Bearer", token);
            req.Headers.TryAddWithoutValidation("Origin", "https://music.apple.com");
            req.Headers.TryAddWithoutValidation("Referer", "https://music.apple.com/");

            using var resp = await _http.SendAsync(req, cancellationToken).ConfigureAwait(false);
            if (!resp.IsSuccessStatusCode)
            {
                Log($"[Catalog] Web Search HTTP {(int)resp.StatusCode} ({storefront}, term=\"{term}\")");
                if ((int)resp.StatusCode == 401)
                {
                    _cachedWebToken = null;
                    _tokenExpiresAt = DateTimeOffset.MinValue;
                }

                return [];
            }

            await using var stream = await resp.Content.ReadAsStreamAsync(cancellationToken).ConfigureAwait(false);
            using var doc = await JsonDocument.ParseAsync(stream, cancellationToken: cancellationToken).ConfigureAwait(false);
            if (doc.RootElement.TryGetProperty("results", out var results)
                && results.TryGetProperty("songs", out var songs)
                && songs.TryGetProperty("data", out var data)
                && data.ValueKind == JsonValueKind.Array)
            {
                var list = new List<CatalogSongInfo>();
                foreach (var item in data.EnumerateArray())
                {
                    var parsed = ParseWebCatalogSong(item);
                    if (parsed is not null)
                    {
                        list.Add(parsed);
                    }
                }

                Log($"[Catalog] Web Search 返回 {list.Count} 条候选 ({storefront}, term=\"{term}\")");
                return list;
            }

            return [];
        }
        catch (Exception ex) when (ex is not OperationCanceledException)
        {
            Log($"[Catalog] Web Search 异常: {ex.Message}");
            return [];
        }
    }

    private async Task<List<CatalogSongInfo>> SearchItunesAsync(
        string term,
        string country,
        string? lang,
        int limit,
        CancellationToken cancellationToken)
    {
        var url = $"https://itunes.apple.com/search?term={Uri.EscapeDataString(term)}&country={Uri.EscapeDataString(country)}&entity=song&limit={limit}";
        if (!string.IsNullOrWhiteSpace(lang))
        {
            url += $"&lang={Uri.EscapeDataString(lang)}";
        }

        try
        {
            using var response = await _http.GetAsync(url, cancellationToken).ConfigureAwait(false);
            if (!response.IsSuccessStatusCode)
            {
                Log($"[Catalog] iTunes Search HTTP {(int)response.StatusCode} ({country}, term=\"{term}\")");
                return [];
            }

            await using var stream = await response.Content.ReadAsStreamAsync(cancellationToken).ConfigureAwait(false);
            using var doc = await JsonDocument.ParseAsync(stream, cancellationToken: cancellationToken).ConfigureAwait(false);
            var list = ParseItunesResults(doc.RootElement);
            Log($"[Catalog] iTunes Search 返回 {list.Count} 条候选 ({country}, lang={lang ?? "default"}, term=\"{term}\")");
            return list;
        }
        catch (Exception ex) when (ex is not OperationCanceledException)
        {
            Log($"[Catalog] iTunes Search 异常: {ex.Message}");
            return [];
        }
    }

    private async Task<CatalogSongInfo?> LookupItunesByIdAsync(
        string trackId,
        string country,
        string lang,
        CancellationToken cancellationToken)
    {
        var url = $"https://itunes.apple.com/lookup?id={Uri.EscapeDataString(trackId)}&country={Uri.EscapeDataString(country)}&lang={Uri.EscapeDataString(lang)}";
        try
        {
            using var response = await _http.GetAsync(url, cancellationToken).ConfigureAwait(false);
            if (!response.IsSuccessStatusCode)
            {
                Log($"[Catalog] iTunes Lookup HTTP {(int)response.StatusCode} (id={trackId}, {country})");
                return null;
            }

            await using var stream = await response.Content.ReadAsStreamAsync(cancellationToken).ConfigureAwait(false);
            using var doc = await JsonDocument.ParseAsync(stream, cancellationToken: cancellationToken).ConfigureAwait(false);
            var list = ParseItunesResults(doc.RootElement);
            return list.FirstOrDefault();
        }
        catch (Exception ex) when (ex is not OperationCanceledException)
        {
            Log($"[Catalog] iTunes Lookup 异常: {ex.Message}");
            return null;
        }
    }

    private static List<CatalogSongInfo> ParseItunesResults(JsonElement root)
    {
        var list = new List<CatalogSongInfo>();
        if (!root.TryGetProperty("results", out var results) || results.ValueKind != JsonValueKind.Array)
        {
            return list;
        }

        foreach (var item in results.EnumerateArray())
        {
            if (item.TryGetProperty("wrapperType", out var wt)
                && wt.ValueKind == JsonValueKind.String
                && !string.Equals(wt.GetString(), "track", StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }

            if (!item.TryGetProperty("trackId", out var idEl) || idEl.ValueKind != JsonValueKind.Number)
            {
                continue;
            }

            var trackId = idEl.GetInt64().ToString();
            var title = GetString(item, "trackName");
            var artist = GetString(item, "artistName");
            var album = GetString(item, "collectionName");
            var genre = GetString(item, "primaryGenreName");
            long? durationMs = item.TryGetProperty("trackTimeMillis", out var durEl) && durEl.ValueKind == JsonValueKind.Number
                ? durEl.GetInt64()
                : null;

            if (string.IsNullOrWhiteSpace(title))
            {
                continue;
            }

            var genres = string.IsNullOrWhiteSpace(genre) ? Array.Empty<string>() : new[] { genre };
            list.Add(new CatalogSongInfo(trackId, title, artist, album, genres, null, durationMs));
        }

        return list;
    }

    private async Task<CatalogSongInfo?> TryFetchWebCatalogByIdAsync(
        string storefront,
        string trackId,
        string? language,
        CancellationToken cancellationToken)
    {
        var token = await GetPublicWebTokenAsync(cancellationToken).ConfigureAwait(false);
        if (string.IsNullOrWhiteSpace(token))
        {
            return null;
        }

        var url = $"https://amp-api.music.apple.com/v1/catalog/{Uri.EscapeDataString(storefront)}/songs/{Uri.EscapeDataString(trackId)}";
        if (!string.IsNullOrWhiteSpace(language))
        {
            url += $"?l={Uri.EscapeDataString(language)}";
        }

        return await FetchWebCatalogSingleSongAsync(url, token, cancellationToken).ConfigureAwait(false);
    }

    private async Task<List<CatalogSongInfo>> TryFetchWebCatalogByIsrcAsync(
        string storefront,
        string isrc,
        string? language,
        CancellationToken cancellationToken)
    {
        var token = await GetPublicWebTokenAsync(cancellationToken).ConfigureAwait(false);
        if (string.IsNullOrWhiteSpace(token))
        {
            return [];
        }

        var url = $"https://amp-api.music.apple.com/v1/catalog/{Uri.EscapeDataString(storefront)}/songs?filter[isrc]={Uri.EscapeDataString(isrc)}";
        if (!string.IsNullOrWhiteSpace(language))
        {
            url += $"&l={Uri.EscapeDataString(language)}";
        }

        return await FetchWebCatalogSongsAsync(url, token, cancellationToken).ConfigureAwait(false);
    }

    private async Task<CatalogSongInfo?> FetchWebCatalogSingleSongAsync(
        string url,
        string token,
        CancellationToken cancellationToken)
    {
        var list = await FetchWebCatalogSongsAsync(url, token, cancellationToken).ConfigureAwait(false);
        return list.FirstOrDefault();
    }

    private async Task<List<CatalogSongInfo>> FetchWebCatalogSongsAsync(
        string url,
        string token,
        CancellationToken cancellationToken)
    {
        try
        {
            using var req = new HttpRequestMessage(HttpMethod.Get, url);
            req.Headers.Authorization = new AuthenticationHeaderValue("Bearer", token);
            req.Headers.TryAddWithoutValidation("Origin", "https://music.apple.com");
            req.Headers.TryAddWithoutValidation("Referer", "https://music.apple.com/");

            using var resp = await _http.SendAsync(req, cancellationToken).ConfigureAwait(false);
            if (!resp.IsSuccessStatusCode)
            {
                if ((int)resp.StatusCode == 401)
                {
                    _cachedWebToken = null;
                    _tokenExpiresAt = DateTimeOffset.MinValue;
                }

                return [];
            }

            await using var stream = await resp.Content.ReadAsStreamAsync(cancellationToken).ConfigureAwait(false);
            using var doc = await JsonDocument.ParseAsync(stream, cancellationToken: cancellationToken).ConfigureAwait(false);

            if (!doc.RootElement.TryGetProperty("data", out var data)
                || data.ValueKind != JsonValueKind.Array
                || data.GetArrayLength() == 0)
            {
                return [];
            }

            var list = new List<CatalogSongInfo>();
            foreach (var item in data.EnumerateArray())
            {
                var parsed = ParseWebCatalogSong(item);
                if (parsed is not null)
                {
                    list.Add(parsed);
                }
            }

            return list;
        }
        catch (Exception ex) when (ex is not OperationCanceledException)
        {
            Log($"[Catalog] Web Catalog 请求异常: {ex.Message}");
            return [];
        }
    }

    /// <summary>
    /// Disambiguates multiple regional releases returned by filter[isrc] using album match,
    /// relaxed 15s duration tolerance, and native script quality (ported from AM++ v1.7.6-beta).
    /// </summary>
    public static CatalogSongInfo? DisambiguateIsrcCandidates(
        CatalogSongInfo accountSong,
        string targetLanguage,
        IReadOnlyList<CatalogSongInfo> candidates)
    {
        if (candidates.Count == 0)
        {
            return null;
        }

        var normAccountAlbum = NormalizeComparable(StripAlbumReleaseSuffix(accountSong.AlbumTitle));
        var targetMs = accountSong.TrackTimeMillis;

        CatalogSongInfo? best = null;
        var bestScore = int.MinValue;

        foreach (var cand in candidates)
        {
            if (ScopeConfig.IsSuspiciousJapaneseLatinFallback(targetLanguage, cand.Title, accountSong.Title))
            {
                continue;
            }

            var score = 0;

            if (!string.IsNullOrWhiteSpace(accountSong.TrackId)
                && string.Equals(accountSong.TrackId, cand.TrackId, StringComparison.Ordinal))
            {
                score += 80;
            }

            var candAlbum = NormalizeComparable(StripAlbumReleaseSuffix(cand.AlbumTitle));
            if (normAccountAlbum.Length > 0 && candAlbum.Length > 0)
            {
                if (candAlbum == normAccountAlbum)
                {
                    score += 45;
                }
                else if (candAlbum.Contains(normAccountAlbum, StringComparison.Ordinal)
                         || normAccountAlbum.Contains(candAlbum, StringComparison.Ordinal))
                {
                    score += 22;
                }
            }

            if (targetMs.HasValue && cand.TrackTimeMillis.HasValue)
            {
                var diffMs = Math.Abs(targetMs.Value - cand.TrackTimeMillis.Value);
                if (diffMs <= 2500)
                {
                    score += 30;
                }
                else if (diffMs <= 8000)
                {
                    score += 18;
                }
                else if (diffMs <= 15000)
                {
                    // Relaxed 15s ISRC duration tolerance (AM++ v1.7.6-beta).
                    score += 8;
                }
                else
                {
                    score -= 25;
                }
            }

            if (ScopeConfig.IsJapaneseLanguage(targetLanguage))
            {
                if (ScopeConfig.ContainsKana(cand.Title) || ScopeConfig.ContainsKana(cand.Artist))
                {
                    score += 20;
                }
                else if (ScopeConfig.ContainsHan(cand.Title) || ScopeConfig.ContainsHan(cand.Artist))
                {
                    score += 10;
                }
            }

            if (score > bestScore)
            {
                bestScore = score;
                best = cand;
            }
        }

        return best;
    }

    private static CatalogSongInfo? ParseWebCatalogSong(JsonElement item)
    {
        var id = GetString(item, "id");
        if (!item.TryGetProperty("attributes", out var attrs) || attrs.ValueKind != JsonValueKind.Object)
        {
            return null;
        }

        var title = GetString(attrs, "name");
        var artist = GetString(attrs, "artistName");
        var album = GetString(attrs, "albumName");
        var isrc = GetString(attrs, "isrc");
        long? durationMs = attrs.TryGetProperty("durationInMillis", out var durEl) && durEl.ValueKind == JsonValueKind.Number
            ? durEl.GetInt64()
            : null;

        var genres = new List<string>();
        if (attrs.TryGetProperty("genreNames", out var genresEl) && genresEl.ValueKind == JsonValueKind.Array)
        {
            foreach (var g in genresEl.EnumerateArray())
            {
                if (g.ValueKind == JsonValueKind.String)
                {
                    var gs = g.GetString();
                    if (!string.IsNullOrWhiteSpace(gs))
                    {
                        genres.Add(gs);
                    }
                }
            }
        }

        if (string.IsNullOrWhiteSpace(title) || string.IsNullOrWhiteSpace(id))
        {
            return null;
        }

        return new CatalogSongInfo(
            id,
            title,
            artist,
            album,
            genres,
            string.IsNullOrWhiteSpace(isrc) ? null : isrc,
            durationMs);
    }

    private async Task<string?> GetPublicWebTokenAsync(CancellationToken cancellationToken)
    {
        var now = DateTimeOffset.UtcNow;
        if (!string.IsNullOrWhiteSpace(_cachedWebToken) && now < _tokenExpiresAt)
        {
            return _cachedWebToken;
        }

        if (now < _tokenRetryAfter)
        {
            return null;
        }

        await _tokenLock.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            now = DateTimeOffset.UtcNow;
            if (!string.IsNullOrWhiteSpace(_cachedWebToken) && now < _tokenExpiresAt)
            {
                return _cachedWebToken;
            }

            if (now < _tokenRetryAfter)
            {
                return null;
            }

            var html = await _http.GetStringAsync("https://music.apple.com/us/browse", cancellationToken).ConfigureAwait(false);
            var jsMatches = IndexJsRegex().Matches(html);
            var jsPaths = new List<string>();
            foreach (Match m in jsMatches)
            {
                if (m.Success && !jsPaths.Contains(m.Value, StringComparer.Ordinal))
                {
                    jsPaths.Add(m.Value);
                }
            }

            if (jsPaths.Count == 0)
            {
                // Fallback: look for any /assets/*.js module script referenced in HTML.
                foreach (Match m in AnyAssetJsRegex().Matches(html))
                {
                    if (m.Success && !jsPaths.Contains(m.Value, StringComparer.Ordinal))
                    {
                        jsPaths.Add(m.Value);
                        if (jsPaths.Count >= 5)
                        {
                            break;
                        }
                    }
                }
            }

            if (jsPaths.Count == 0)
            {
                Log("[Catalog] 未能从 music.apple.com 提取前端 JS 路径，将降级使用 iTunes API");
                _tokenRetryAfter = now.AddMinutes(10);
                return null;
            }

            foreach (var jsPath in jsPaths.Take(5))
            {
                var jsUrl = jsPath.StartsWith("http", StringComparison.OrdinalIgnoreCase)
                    ? jsPath
                    : "https://music.apple.com" + (jsPath.StartsWith('/') ? jsPath : "/" + jsPath);

                string jsContent;
                try
                {
                    jsContent = await _http.GetStringAsync(jsUrl, cancellationToken).ConfigureAwait(false);
                }
                catch
                {
                    continue;
                }

                var token = ExtractEs256Jwt(jsContent);
                if (!string.IsNullOrWhiteSpace(token))
                {
                    _cachedWebToken = token;
                    _tokenExpiresAt = now.AddHours(6);
                    Log($"[Catalog] 已获取 Apple Music 网页目录匿名 Token (来自 {Path.GetFileName(jsPath)})");
                    return _cachedWebToken;
                }
            }

            Log("[Catalog] 未能从 Apple Music JS 提取匿名 Token，将降级使用 iTunes API");
            _tokenRetryAfter = now.AddMinutes(10);
            return null;
        }
        catch (Exception ex) when (ex is not OperationCanceledException)
        {
            Log($"[Catalog] 获取网页目录 Token 失败（将降级使用 iTunes API）: {ex.Message}");
            _tokenRetryAfter = DateTimeOffset.UtcNow.AddMinutes(5);
            return null;
        }
        finally
        {
            _tokenLock.Release();
        }
    }

    public static CatalogSongInfo? SelectBestCandidate(
        RawSmtcTrack track,
        IReadOnlyList<CatalogSongInfo> candidates,
        Action<string>? log = null)
    {
        if (candidates.Count == 0)
        {
            return null;
        }

        var normTitle = NormalizeComparable(StripParentheticalNoise(track.Title));
        var normArtist = NormalizeComparable(track.Artist);
        var normAlbum = NormalizeComparable(StripAlbumReleaseSuffix(track.AlbumTitle));
        var targetMs = track.Duration.HasValue && track.Duration.Value.TotalMilliseconds > 1000
            ? (long)track.Duration.Value.TotalMilliseconds
            : (long?)null;

        var trackTitleIsCjk = ScopeConfig.ContainsCjkKanaOrHangul(track.Title);
        var trackArtistIsCjk = ScopeConfig.ContainsCjkKanaOrHangul(track.Artist);

        CatalogSongInfo? best = null;
        var bestScore = int.MinValue;

        for (var i = 0; i < candidates.Count; i++)
        {
            var cand = candidates[i];
            var score = 0;
            var positiveSignals = 0;

            var cTitle = NormalizeComparable(StripParentheticalNoise(cand.Title));
            var cArtist = NormalizeComparable(cand.Artist);
            var cAlbum = NormalizeComparable(StripAlbumReleaseSuffix(cand.AlbumTitle));

            var candTitleIsCjk = ScopeConfig.ContainsCjkKanaOrHangul(cand.Title);
            var candArtistIsCjk = ScopeConfig.ContainsCjkKanaOrHangul(cand.Artist);

            if (cTitle == normTitle && normTitle.Length > 0)
            {
                score += 60;
                positiveSignals++;
            }
            else if (normTitle.Length > 0 && cTitle.Length > 0
                     && (cTitle.Contains(normTitle, StringComparison.Ordinal) || normTitle.Contains(cTitle, StringComparison.Ordinal)))
            {
                score += 35;
                positiveSignals++;
            }
            else if (trackTitleIsCjk != candTitleIsCjk)
            {
                // Cross-script localized title (e.g. "加州旅馆" vs "Hotel California", or "Yoru ni Kakeru" vs "夜に駆ける"):
                // Do not heavily penalize; rely on artist, album, duration, and search ranking.
                score += 0;
            }
            else
            {
                score -= 30;
            }

            if (normArtist.Length > 0 && cArtist.Length > 0)
            {
                if (cArtist == normArtist)
                {
                    score += 45;
                    positiveSignals++;
                }
                else if (cArtist.Contains(normArtist, StringComparison.Ordinal) || normArtist.Contains(cArtist, StringComparison.Ordinal))
                {
                    score += 25;
                    positiveSignals++;
                }
                else if (trackArtistIsCjk != candArtistIsCjk)
                {
                    // Cross-script localized artist (e.g. "老鹰乐队" vs "Eagles", "ZUTOMAYO" vs "ずっと真夜中でいいのに。").
                    score += 0;
                }
                else
                {
                    score -= 15;
                }
            }

            if (normAlbum.Length > 0 && cAlbum.Length > 0)
            {
                if (cAlbum == normAlbum)
                {
                    score += 25;
                    positiveSignals++;
                }
                else if (cAlbum.Contains(normAlbum, StringComparison.Ordinal) || normAlbum.Contains(cAlbum, StringComparison.Ordinal))
                {
                    score += 12;
                    positiveSignals++;
                }
            }

            if (targetMs.HasValue && cand.TrackTimeMillis.HasValue)
            {
                var diffMs = Math.Abs(targetMs.Value - cand.TrackTimeMillis.Value);
                if (diffMs <= 2500)
                {
                    score += 35;
                    positiveSignals++;
                }
                else if (diffMs <= 5000)
                {
                    score += 18;
                    positiveSignals++;
                }
                else if (diffMs >= 20000)
                {
                    score -= 20;
                }
            }

            // Apple's search server already ranks localized alias matches near the top.
            if (i == 0)
            {
                score += 15;
            }
            else if (i == 1)
            {
                score += 8;
            }
            else if (i == 2)
            {
                score += 4;
            }

            if (positiveSignals > 0 && score > bestScore)
            {
                bestScore = score;
                best = cand;
            }
        }

        if (best is not null && bestScore >= 25)
        {
            return best;
        }

        if (candidates.Count > 0)
        {
            var top = candidates[0];
            log?.Invoke($"[Catalog] 候选未通过匹配阈值 (bestScore={bestScore}): top=\"{top.Title}\" - \"{top.Artist}\" (dur={top.TrackTimeMillis}ms)");
        }

        return null;
    }

    private static (string WebLang, string? ItunesLang) DefaultLanguageForStorefront(string storefront) =>
        storefront.ToLowerInvariant() switch
        {
            "cn" => ("zh-Hans-CN", "zh_cn"),
            "hk" => ("zh-Hant-HK", "zh_hk"),
            "tw" => ("zh-Hant-TW", "zh_tw"),
            "jp" => ("ja-JP", "ja_jp"),
            "kr" => ("ko-KR", "ko_kr"),
            _ => ("en-US", "en_us")
        };

    private static string StripParentheticalNoise(string? text)
    {
        if (string.IsNullOrWhiteSpace(text))
        {
            return string.Empty;
        }

        var cleaned = TrailingFeatRegex().Replace(text, string.Empty).Trim();
        return cleaned.Length > 0 ? cleaned : text.Trim();
    }

    private static string StripAlbumReleaseSuffix(string? text)
    {
        if (string.IsNullOrWhiteSpace(text))
        {
            return string.Empty;
        }

        return AlbumSuffixRegex().Replace(text.Trim(), string.Empty).Trim();
    }

    private static string NormalizeComparable(string? text)
    {
        if (string.IsNullOrWhiteSpace(text))
        {
            return string.Empty;
        }

        var sb = new StringBuilder(text.Length);
        foreach (var rune in text.Trim().ToLowerInvariant().EnumerateRunes())
        {
            if (Rune.IsLetterOrDigit(rune))
            {
                sb.Append(rune.ToString());
            }
        }

        return sb.ToString();
    }

    private static string GetString(JsonElement obj, string propertyName)
    {
        return obj.TryGetProperty(propertyName, out var el) && el.ValueKind == JsonValueKind.String
            ? el.GetString() ?? string.Empty
            : string.Empty;
    }

    public static string? ExtractEs256Jwt(string jsContent)
    {
        if (string.IsNullOrEmpty(jsContent))
        {
            return null;
        }

        foreach (Match match in JwtRegex().Matches(jsContent))
        {
            if (!match.Success)
            {
                continue;
            }

            var candidate = match.Value;
            var dotIdx = candidate.IndexOf('.');
            if (dotIdx <= 0)
            {
                continue;
            }

            var headerB64 = candidate[..dotIdx].Replace('-', '+').Replace('_', '/');
            var pad = headerB64.Length % 4;
            if (pad > 0)
            {
                headerB64 += new string('=', 4 - pad);
            }

            try
            {
                var headerJson = Encoding.UTF8.GetString(Convert.FromBase64String(headerB64));
                if (headerJson.Contains("ES256", StringComparison.OrdinalIgnoreCase))
                {
                    return candidate;
                }
            }
            catch
            {
                // Ignore non-JWT base64 false positives.
            }
        }

        return null;
    }

    private void Log(string message) => DiagnosticLog?.Invoke(message);

    [GeneratedRegex(@"/assets/index[~-][a-zA-Z0-9._-]+\.js", RegexOptions.Compiled)]
    private static partial Regex IndexJsRegex();

    [GeneratedRegex(@"/assets/[a-zA-Z0-9._~-]+\.js", RegexOptions.Compiled)]
    private static partial Regex AnyAssetJsRegex();

    [GeneratedRegex(@"eyJ[A-Za-z0-9_-]{10,}\.eyJ[A-Za-z0-9_-]{20,}\.[A-Za-z0-9_-]{20,}", RegexOptions.Compiled)]
    private static partial Regex JwtRegex();

    [GeneratedRegex(@"\s*[\(\[（](?:feat\.?|ft\.?|with)\s+[^\)\]）]+[\)\]）]\s*$", RegexOptions.IgnoreCase | RegexOptions.Compiled)]
    private static partial Regex TrailingFeatRegex();

    [GeneratedRegex(@"\s*-\s*(?:Single|EP)\s*$", RegexOptions.IgnoreCase | RegexOptions.Compiled)]
    private static partial Regex AlbumSuffixRegex();
}
