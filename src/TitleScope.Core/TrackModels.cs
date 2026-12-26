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
    private static readonly string[] ArtistAlbumSeparators = [" — ", " \u2014 ", " – ", " \u2013 "];

    public static RawSmtcTrack Normalize(RawSmtcTrack raw, bool splitArtistAlbumDash)
    {
        var title = (raw.Title ?? string.Empty).Trim();
        var artist = (raw.Artist ?? string.Empty).Trim();
        var album = (raw.AlbumTitle ?? string.Empty).Trim();
        var albumArtist = (raw.AlbumArtist ?? string.Empty).Trim();

        if (splitArtistAlbumDash && !string.IsNullOrEmpty(artist))
        {
            foreach (var sep in ArtistAlbumSeparators)
            {
                var idx = artist.IndexOf(sep, StringComparison.Ordinal);
                if (idx > 0 && idx + sep.Length < artist.Length)
                {
                    var leftArtist = artist[..idx].Trim();
                    var rightAlbum = artist[(idx + sep.Length)..].Trim();

                    // Apple Music Windows commonly outputs "Artist — Album" with empty AlbumTitle,
                    // or with AlbumTitle duplicating the right-hand side.
                    if (string.IsNullOrEmpty(album)
                        || string.Equals(album, rightAlbum, StringComparison.OrdinalIgnoreCase)
                        || album.Contains(rightAlbum, StringComparison.OrdinalIgnoreCase))
                    {
                        artist = leftArtist;
                        if (string.IsNullOrEmpty(album))
                        {
                            album = rightAlbum;
                        }
                    }

                    break;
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
