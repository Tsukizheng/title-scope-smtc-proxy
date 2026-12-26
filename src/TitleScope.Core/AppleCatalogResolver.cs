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
/// public iTunes Search/Lookup APIs and (optionally) Apple Music's public web catalog API for ISRC/genres.
/// </summary>
public sealed partial class AppleCatalogResolver : IAppleCatalogResolver
{
    private readonly HttpClient _http;
    private readonly SemaphoreSlim _tokenLock = new(1, 1);
    private string? _cachedWebToken;
    private DateTimeOffset _tokenExpiresAt = DateTimeOffset.MinValue;
    private DateTimeOffset _tokenRetryAfter = DateTimeOffset.MinValue;

    public AppleCatalogResolver(HttpClient? httpClient = null)
    {
        _http = httpClient ?? CreateDefaultHttpClient();
    }

    public static HttpClient CreateDefaultHttpClient()
    {
        var client = new HttpClient
        {
            Timeout = TimeSpan.FromSeconds(10)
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
        var query = string.IsNullOrWhiteSpace(track.Artist)
            ? track.Title
            : $"{track.Title} {track.Artist}";

        var candidates = await SearchItunesAsync(query, storefront, null, 10, cancellationToken).ConfigureAwait(false);
        if (candidates.Count == 0 && !string.IsNullOrWhiteSpace(track.Title))
        {
            candidates = await SearchItunesAsync(track.Title, storefront, null, 10, cancellationToken).ConfigureAwait(false);
        }

        var best = SelectBestCandidate(track, candidates);
        if (best is null)
        {
            return null;
        }

        if (config.EnableAppleMusicWebCatalogApi)
        {
            var enriched = await TryFetchWebCatalogByIdAsync(storefront, best.TrackId, null, cancellationToken).ConfigureAwait(false);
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
            // for a Japanese Han title (e.g. Ghibli soundtracks), retry via ISRC filter in the original storefront.
            if (!string.IsNullOrWhiteSpace(accountSong.Isrc)
                && (result is null
                    || ScopeConfig.IsSuspiciousJapaneseLatinFallback(targetLanguage, result.Title, accountSong.Title)))
            {
                var byIsrc = await TryFetchWebCatalogByIsrcAsync(targetStorefront, accountSong.Isrc, targetLanguage, cancellationToken)
                    .ConfigureAwait(false);
                if (byIsrc is not null
                    && !ScopeConfig.IsSuspiciousJapaneseLatinFallback(targetLanguage, byIsrc.Title, accountSong.Title))
                {
                    result = byIsrc;
                }
            }
        }

        if (result is null)
        {
            result = await LookupItunesByIdAsync(accountSong.TrackId, targetStorefront, itunesLang, cancellationToken)
                .ConfigureAwait(false);
        }

        return result;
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
                return [];
            }

            await using var stream = await response.Content.ReadAsStreamAsync(cancellationToken).ConfigureAwait(false);
            using var doc = await JsonDocument.ParseAsync(stream, cancellationToken: cancellationToken).ConfigureAwait(false);
            return ParseItunesResults(doc.RootElement);
        }
        catch
        {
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
                return null;
            }

            await using var stream = await response.Content.ReadAsStreamAsync(cancellationToken).ConfigureAwait(false);
            using var doc = await JsonDocument.ParseAsync(stream, cancellationToken: cancellationToken).ConfigureAwait(false);
            var list = ParseItunesResults(doc.RootElement);
            return list.FirstOrDefault();
        }
        catch
        {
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

    private async Task<CatalogSongInfo?> TryFetchWebCatalogByIsrcAsync(
        string storefront,
        string isrc,
        string? language,
        CancellationToken cancellationToken)
    {
        var token = await GetPublicWebTokenAsync(cancellationToken).ConfigureAwait(false);
        if (string.IsNullOrWhiteSpace(token))
        {
            return null;
        }

        var url = $"https://amp-api.music.apple.com/v1/catalog/{Uri.EscapeDataString(storefront)}/songs?filter[isrc]={Uri.EscapeDataString(isrc)}";
        if (!string.IsNullOrWhiteSpace(language))
        {
            url += $"&l={Uri.EscapeDataString(language)}";
        }

        return await FetchWebCatalogSingleSongAsync(url, token, cancellationToken).ConfigureAwait(false);
    }

    private async Task<CatalogSongInfo?> FetchWebCatalogSingleSongAsync(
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

                return null;
            }

            await using var stream = await resp.Content.ReadAsStreamAsync(cancellationToken).ConfigureAwait(false);
            using var doc = await JsonDocument.ParseAsync(stream, cancellationToken: cancellationToken).ConfigureAwait(false);

            if (!doc.RootElement.TryGetProperty("data", out var data)
                || data.ValueKind != JsonValueKind.Array
                || data.GetArrayLength() == 0)
            {
                return null;
            }

            var item = data[0];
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

            if (string.IsNullOrWhiteSpace(title))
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
        catch
        {
            return null;
        }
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
            var jsMatch = IndexJsRegex().Match(html);
            if (!jsMatch.Success)
            {
                _tokenRetryAfter = now.AddMinutes(10);
                return null;
            }

            var jsPath = jsMatch.Value;
            var jsUrl = jsPath.StartsWith("http", StringComparison.OrdinalIgnoreCase)
                ? jsPath
                : "https://music.apple.com" + (jsPath.StartsWith('/') ? jsPath : "/" + jsPath);

            var jsContent = await _http.GetStringAsync(jsUrl, cancellationToken).ConfigureAwait(false);
            var jwtMatch = JwtRegex().Match(jsContent);
            if (!jwtMatch.Success)
            {
                _tokenRetryAfter = now.AddMinutes(10);
                return null;
            }

            _cachedWebToken = jwtMatch.Value;
            _tokenExpiresAt = now.AddHours(6);
            return _cachedWebToken;
        }
        catch
        {
            _tokenRetryAfter = DateTimeOffset.UtcNow.AddMinutes(5);
            return null;
        }
        finally
        {
            _tokenLock.Release();
        }
    }

    internal static CatalogSongInfo? SelectBestCandidate(RawSmtcTrack track, IReadOnlyList<CatalogSongInfo> candidates)
    {
        if (candidates.Count == 0)
        {
            return null;
        }

        var normTitle = NormalizeComparable(track.Title);
        var normArtist = NormalizeComparable(track.Artist);
        var normAlbum = NormalizeComparable(track.AlbumTitle);
        var targetMs = track.Duration.HasValue && track.Duration.Value.TotalMilliseconds > 1000
            ? (long)track.Duration.Value.TotalMilliseconds
            : (long?)null;

        CatalogSongInfo? best = null;
        var bestScore = int.MinValue;

        foreach (var cand in candidates)
        {
            var score = 0;
            var cTitle = NormalizeComparable(cand.Title);
            var cArtist = NormalizeComparable(cand.Artist);
            var cAlbum = NormalizeComparable(cand.AlbumTitle);

            if (cTitle == normTitle && normTitle.Length > 0)
            {
                score += 60;
            }
            else if (normTitle.Length > 0 && (cTitle.Contains(normTitle, StringComparison.Ordinal) || normTitle.Contains(cTitle, StringComparison.Ordinal)))
            {
                score += 30;
            }
            else
            {
                score -= 40;
            }

            if (normArtist.Length > 0)
            {
                if (cArtist == normArtist)
                {
                    score += 45;
                }
                else if (cArtist.Contains(normArtist, StringComparison.Ordinal) || normArtist.Contains(cArtist, StringComparison.Ordinal))
                {
                    score += 25;
                }
                else
                {
                    score -= 20;
                }
            }

            if (normAlbum.Length > 0 && cAlbum.Length > 0)
            {
                if (cAlbum == normAlbum)
                {
                    score += 25;
                }
                else if (cAlbum.Contains(normAlbum, StringComparison.Ordinal) || normAlbum.Contains(cAlbum, StringComparison.Ordinal))
                {
                    score += 12;
                }
            }

            if (targetMs.HasValue && cand.TrackTimeMillis.HasValue)
            {
                var diffMs = Math.Abs(targetMs.Value - cand.TrackTimeMillis.Value);
                if (diffMs <= 2000)
                {
                    score += 30;
                }
                else if (diffMs <= 5000)
                {
                    score += 15;
                }
                else if (diffMs >= 15000)
                {
                    score -= 25;
                }
            }

            if (score > bestScore)
            {
                bestScore = score;
                best = cand;
            }
        }

        // Require a reasonable match threshold so we never bind a completely unrelated song.
        return bestScore >= 25 ? best : null;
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

    [GeneratedRegex(@"/assets/index[~-][a-zA-Z0-9._-]+\.js", RegexOptions.Compiled)]
    private static partial Regex IndexJsRegex();

    [GeneratedRegex(@"eyJhbGciOiJFUzI1NiIsInR5cCI6IkpXVCIsImtpZCI6[A-Za-z0-9._-]+", RegexOptions.Compiled)]
    private static partial Regex JwtRegex();
}
