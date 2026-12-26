namespace TitleScope.Core;

/// <summary>
/// Snapshot of raw track metadata received from Apple Music's Windows SMTC session.
/// </summary>
public sealed record RawSmtcTrack(
    string Title,
    string Artist,
    string AlbumTitle,
    string AlbumArtist,
    IReadOnlyList<string> Genres,
    TimeSpan? Duration,
    string SourceAppId = ""
)
{
    public bool IsEmpty => string.IsNullOrWhiteSpace(Title) && string.IsNullOrWhiteSpace(Artist);
}

/// <summary>
/// Resolved original-region track metadata.
/// </summary>
public sealed record ResolvedTrackAlias(
    string Language,
    string Title,
    string Artist,
    string AlbumTitle,
    string? TrackId = null,
    string? Isrc = null,
    DateTimeOffset? ResolvedAtUtc = null
);

public enum CorrectionStatus
{
    Unchanged,
    CacheHit,
    Resolved,
    SkippedByPolicy,
    NotFound,
    FilteredOut
}

/// <summary>
/// Result of running a track through <see cref="TitleCorrectionEngine"/>.
/// </summary>
public sealed record CorrectionResult(
    RawSmtcTrack NormalizedInput,
    string EffectiveTitle,
    string EffectiveArtist,
    string EffectiveAlbumTitle,
    CorrectionStatus Status,
    string? ResolvedLanguage = null,
    string? TrackId = null,
    string? Isrc = null,
    string? Reason = null
)
{
    public bool WasModified =>
        !string.Equals(NormalizedInput.Title, EffectiveTitle, StringComparison.Ordinal)
        || !string.Equals(NormalizedInput.Artist, EffectiveArtist, StringComparison.Ordinal)
        || !string.Equals(NormalizedInput.AlbumTitle, EffectiveAlbumTitle, StringComparison.Ordinal);
}

/// <summary>
/// Handles Windows Apple Music SMTC quirks, most notably the "Artist — AlbumTitle" combined Artist string.
/// </summary>
public static class AppleMusicSmtcNormalizer
{
    private const string EmDashSep = " \u2014 ";
    private const string EnDashSep = " \u2013 ";

    public static RawSmtcTrack Normalize(RawSmtcTrack raw, bool splitArtistAlbumDash)
    {
        var title = (raw.Title ?? string.Empty).Trim();
        var artist = (raw.Artist ?? string.Empty).Trim();
        var album = (raw.AlbumTitle ?? string.Empty).Trim();
        var albumArtist = (raw.AlbumArtist ?? string.Empty).Trim();

        if (splitArtistAlbumDash && !string.IsNullOrEmpty(artist))
        {
            // Apple Music on Windows consistently formats SMTC Artist as "Artist — Album" (em-dash).
            // Always split on em-dash even when AlbumTitle is already populated with a slightly different suffix (e.g. "- Single" / "- EP").
            var emIdx = artist.IndexOf(EmDashSep, StringComparison.Ordinal);
            if (emIdx > 0 && emIdx + EmDashSep.Length < artist.Length)
            {
                var leftArtist = artist[..emIdx].Trim();
                var rightAlbum = artist[(emIdx + EmDashSep.Length)..].Trim();
                artist = leftArtist;
                if (string.IsNullOrEmpty(album))
                {
                    album = rightAlbum;
                }
            }
            else
            {
                var enIdx = artist.IndexOf(EnDashSep, StringComparison.Ordinal);
                if (enIdx > 0 && enIdx + EnDashSep.Length < artist.Length)
                {
                    var leftArtist = artist[..enIdx].Trim();
                    var rightAlbum = artist[(enIdx + EnDashSep.Length)..].Trim();
                    if (string.IsNullOrEmpty(album)
                        || string.Equals(album, rightAlbum, StringComparison.OrdinalIgnoreCase)
                        || album.Contains(rightAlbum, StringComparison.OrdinalIgnoreCase)
                        || rightAlbum.Contains(album, StringComparison.OrdinalIgnoreCase))
                    {
                        artist = leftArtist;
                        if (string.IsNullOrEmpty(album))
                        {
                            album = rightAlbum;
                        }
                    }
                }
            }
        }

        if (string.IsNullOrEmpty(albumArtist))
        {
            albumArtist = artist;
        }

        return raw with
        {
            Title = title,
            Artist = artist,
            AlbumTitle = album,
            AlbumArtist = albumArtist
        };
    }

    public static string BuildTrackCacheKey(RawSmtcTrack track)
    {
        var durationBucket = track.Duration.HasValue && track.Duration.Value.TotalSeconds > 0
            ? ((int)Math.Round(track.Duration.Value.TotalSeconds / 3.0) * 3).ToString()
            : "0";
        return $"{track.Title.Trim().ToLowerInvariant()}|{track.Artist.Trim().ToLowerInvariant()}|{track.AlbumTitle.Trim().ToLowerInvariant()}|{durationBucket}";
    }

    public static string NormalizeArtistKey(string? artist)
    {
        return (artist ?? string.Empty).Trim().ToLowerInvariant();
    }
}
