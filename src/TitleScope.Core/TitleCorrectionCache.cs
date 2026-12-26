using System.Collections.Concurrent;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace TitleScope.Core;

/// <summary>
/// Thread-safe persistent cache for resolved track aliases and confirmed artist original languages.
/// </summary>
public sealed class TitleCorrectionCache
{
    public const string FileName = "cache.json";

    private sealed class CacheSnapshot
    {
        public Dictionary<string, ResolvedTrackAlias> Tracks { get; set; } = new(StringComparer.Ordinal);
        public Dictionary<string, string> ArtistLanguages { get; set; } = new(StringComparer.Ordinal);
    }

    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        WriteIndented = true,
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull
    };

    private readonly ConcurrentDictionary<string, ResolvedTrackAlias> _tracks = new(StringComparer.Ordinal);
    private readonly ConcurrentDictionary<string, string> _artistLanguages = new(StringComparer.Ordinal);
    private readonly object _persistLock = new();
    private readonly string? _cacheFilePath;

    public TitleCorrectionCache(string? dataDirectory = null)
    {
        if (!string.IsNullOrWhiteSpace(dataDirectory))
        {
            _cacheFilePath = Path.Combine(dataDirectory, FileName);
            LoadFromDisk();
        }
    }

    public int TrackCount => _tracks.Count;
    public int ArtistLanguageCount => _artistLanguages.Count;

    public bool TryGetTrack(string key, out ResolvedTrackAlias? alias)
    {
        return _tracks.TryGetValue(key, out alias);
    }

    public void PutTrack(string key, ResolvedTrackAlias alias)
    {
        _tracks[key] = alias with { ResolvedAtUtc = alias.ResolvedAtUtc ?? DateTimeOffset.UtcNow };
        PersistToDisk();
    }

    public bool RemoveTrack(string key)
    {
        var removed = _tracks.TryRemove(key, out _);
        if (removed)
        {
            PersistToDisk();
        }

        return removed;
    }

    public string? GetArtistLanguage(string? artist)
    {
        var key = AppleMusicSmtcNormalizer.NormalizeArtistKey(artist);
        if (key.Length == 0)
        {
            return null;
        }

        return _artistLanguages.TryGetValue(key, out var lang) ? lang : null;
    }

    /// <summary>
    /// Records an artist's confirmed original-region language.
    /// Protects confirmed non-English artists (e.g. ja-JP Joe Hisaishi) from being overwritten by en-US.
    /// </summary>
    public void RememberArtistLanguage(string? artist, string? language)
    {
        var key = AppleMusicSmtcNormalizer.NormalizeArtistKey(artist);
        if (key.Length == 0 || string.IsNullOrWhiteSpace(language))
        {
            return;
        }

        var normalizedLang = language.Trim();
        if (_artistLanguages.TryGetValue(key, out var existing)
            && ScopeConfig.IsConflictingEnglishAliasForKnownLanguage(normalizedLang, existing))
        {
            return;
        }

        if (!_artistLanguages.TryGetValue(key, out existing)
            || !string.Equals(existing, normalizedLang, StringComparison.OrdinalIgnoreCase))
        {
            _artistLanguages[key] = normalizedLang;
            PersistToDisk();
        }
    }

    /// <summary>
    /// Removes cached entries whose language is disallowed by the current <see cref="ScopeConfig"/>.
    /// </summary>
    public int PruneDisallowed(ScopeConfig config)
    {
        if (!config.FilterCachedAliases)
        {
            return 0;
        }

        var removed = 0;
        foreach (var pair in _tracks.ToArray())
        {
            if (!config.IsAliasAllowed(pair.Value.Language, pair.Value.Title, pair.Value.Artist))
            {
                if (_tracks.TryRemove(pair.Key, out _))
                {
                    removed++;
                }
            }
        }

        if (removed > 0)
        {
            PersistToDisk();
        }

        return removed;
    }

    public void Clear()
    {
        _tracks.Clear();
        _artistLanguages.Clear();
        PersistToDisk();
    }

    private void LoadFromDisk()
    {
        if (string.IsNullOrWhiteSpace(_cacheFilePath) || !File.Exists(_cacheFilePath))
        {
            return;
        }

        try
        {
            var json = File.ReadAllText(_cacheFilePath, Encoding.UTF8);
            var snapshot = JsonSerializer.Deserialize<CacheSnapshot>(json, JsonOptions);
            if (snapshot is null)
            {
                return;
            }

            foreach (var kv in snapshot.Tracks)
            {
                _tracks[kv.Key] = kv.Value;
            }

            foreach (var kv in snapshot.ArtistLanguages)
            {
                _artistLanguages[kv.Key] = kv.Value;
            }
        }
        catch
        {
            // Ignore corrupted cache file and start clean.
        }
    }

    private void PersistToDisk()
    {
        if (string.IsNullOrWhiteSpace(_cacheFilePath))
        {
            return;
        }

        lock (_persistLock)
        {
            try
            {
                var dir = Path.GetDirectoryName(_cacheFilePath);
                if (!string.IsNullOrEmpty(dir))
                {
                    Directory.CreateDirectory(dir);
                }

                var snapshot = new CacheSnapshot
                {
                    Tracks = new Dictionary<string, ResolvedTrackAlias>(_tracks, StringComparer.Ordinal),
                    ArtistLanguages = new Dictionary<string, string>(_artistLanguages, StringComparer.Ordinal)
                };

                var json = JsonSerializer.Serialize(snapshot, JsonOptions);
                var temp = _cacheFilePath + ".tmp";
                File.WriteAllText(temp, json, Encoding.UTF8);
                File.Move(temp, _cacheFilePath, overwrite: true);
            }
            catch
            {
                // Never crash caller on disk cache write error.
            }
        }
    }
}
