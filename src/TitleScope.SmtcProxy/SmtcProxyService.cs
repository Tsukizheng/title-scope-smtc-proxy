using System.Security.Cryptography;
using TitleScope.Core;
using Windows.Media;
using Windows.Media.Control;
using Windows.Media.Playback;
using Windows.Storage.Streams;

namespace TitleScope.SmtcProxy;

public sealed record ProxyStatusSnapshot(
    bool ConnectedToAppleMusic,
    string SourceAppId,
    string PlaybackStateText,
    string RawTitle,
    string RawArtist,
    string RawAlbum,
    string EffectiveTitle,
    string EffectiveArtist,
    string EffectiveAlbum,
    string ResolutionDetail,
    int CacheTrackCount,
    int CacheArtistCount
);

/// <summary>
/// Monitors Apple Music's Windows SMTC session, resolves original-region metadata via
/// <see cref="TitleCorrectionEngine"/>, and publishes a virtual SMTC session for downstream apps like Lyricify.
/// </summary>
public sealed class SmtcProxyService : IDisposable
{
    private readonly TitleCorrectionEngine _engine;
    private readonly MediaPlayer _mediaPlayer;
    private readonly SystemMediaTransportControls _proxySmtc;
    private readonly System.Threading.Timer _timelineSyncTimer;
    private readonly object _sessionLock = new();

    private GlobalSystemMediaTransportControlsSessionManager? _sessionManager;
    private GlobalSystemMediaTransportControlsSession? _sourceSession;
    private CancellationTokenSource? _resolveCts;
    private long _trackGeneration;
    private bool _disposed;

    private RawSmtcTrack? _lastRawTrack;
    private CorrectionResult? _lastResult;
    private RandomAccessStreamReference? _latestThumbnailRef;
    private string? _latestThumbnailHash;
    private string _publishedTitle = string.Empty;
    private string _publishedArtist = string.Empty;
    private string _publishedAlbum = string.Empty;
    private string _publishedAlbumArtist = string.Empty;
    private string _sourceAppId = string.Empty;
    private GlobalSystemMediaTransportControlsSessionPlaybackStatus _lastPlaybackStatus =
        GlobalSystemMediaTransportControlsSessionPlaybackStatus.Closed;

    public event Action<ProxyStatusSnapshot>? StatusChanged;
    public event Action<string>? LogAdded;

    public SmtcProxyService(TitleCorrectionEngine engine)
    {
        _engine = engine;
        _mediaPlayer = new MediaPlayer();
        _mediaPlayer.CommandManager.IsEnabled = false;

        _proxySmtc = _mediaPlayer.SystemMediaTransportControls;
        _proxySmtc.IsEnabled = false;
        _proxySmtc.IsPlayEnabled = true;
        _proxySmtc.IsPauseEnabled = true;
        _proxySmtc.IsNextEnabled = true;
        _proxySmtc.IsPreviousEnabled = true;
        _proxySmtc.IsStopEnabled = true;

        _proxySmtc.ButtonPressed += OnProxyButtonPressed;
        _proxySmtc.PlaybackPositionChangeRequested += OnProxyPlaybackPositionChangeRequested;

        _timelineSyncTimer = new System.Threading.Timer(
            _ => SyncTimelineFromSource(),
            null,
            Timeout.Infinite,
            Timeout.Infinite);
    }

    public async Task StartAsync()
    {
        Log("正在连接 Windows SMTC 会话管理器...");
        _sessionManager = await GlobalSystemMediaTransportControlsSessionManager.RequestAsync();
        _sessionManager.SessionsChanged += OnSessionsChanged;
        _sessionManager.CurrentSessionChanged += OnCurrentSessionChanged;

        AttachBestAppleMusicSession();
        _timelineSyncTimer.Change(TimeSpan.FromSeconds(2), TimeSpan.FromSeconds(2));
        Log("SMTC 代理服务已启动，等待 Apple Music 播放...");
    }

    public void ApplyUpdatedConfig(ScopeConfig config)
    {
        _engine.UpdateConfig(config);
        Log($"配置已更新（日={config.AllowJapanese}, 英={config.AllowEnglish}, 韩={config.AllowKorean}, 中={config.AllowChinese}, 仅罗马音={config.RomajiOnly}, 日语汉字还原={config.RestoreJapaneseHanTitles}）");
        _ = ForceRefreshCurrentTrackAsync();
    }

    public Task ForceRefreshCurrentTrackAsync()
    {
        GlobalSystemMediaTransportControlsSession? session;
        lock (_sessionLock)
        {
            session = _sourceSession;
        }

        if (session is null)
        {
            AttachBestAppleMusicSession();
            return Task.CompletedTask;
        }

        return HandleMediaPropertiesAsync(session, forceRefresh: true);
    }

    public void ClearCacheAndRefresh()
    {
        _engine.Cache.Clear();
        _engine.ClearNegativeCache();
        Log("已清空本地元数据缓存。");
        _ = ForceRefreshCurrentTrackAsync();
    }

    public ProxyStatusSnapshot GetSnapshot()
    {
        var connected = _sourceSession is not null;
        return new ProxyStatusSnapshot(
            connected,
            _sourceAppId,
            _lastPlaybackStatus.ToString(),
            _lastRawTrack?.Title ?? string.Empty,
            _lastRawTrack?.Artist ?? string.Empty,
            _lastRawTrack?.AlbumTitle ?? string.Empty,
            _lastResult?.EffectiveTitle ?? string.Empty,
            _lastResult?.EffectiveArtist ?? string.Empty,
            _lastResult?.EffectiveAlbumTitle ?? string.Empty,
            FormatResolutionDetail(_lastResult),
            _engine.Cache.TrackCount,
            _engine.Cache.ArtistLanguageCount);
    }

    private void OnSessionsChanged(GlobalSystemMediaTransportControlsSessionManager sender, SessionsChangedEventArgs args)
    {
        AttachBestAppleMusicSession();
    }

    private void OnCurrentSessionChanged(GlobalSystemMediaTransportControlsSessionManager sender, CurrentSessionChangedEventArgs args)
    {
        AttachBestAppleMusicSession();
    }

    private void AttachBestAppleMusicSession()
    {
        if (_disposed || _sessionManager is null)
        {
            return;
        }

        GlobalSystemMediaTransportControlsSession? target = null;
        var sessions = _sessionManager.GetSessions();
        var config = _engine.Config;

        foreach (var s in sessions)
        {
            var appId = s.SourceAppUserModelId ?? string.Empty;
            if (appId.Contains("TitleScopeSmtcProxy", StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }

            if (config.MatchesTargetSourceApp(appId))
            {
                target = s;
                break;
            }
        }

        lock (_sessionLock)
        {
            var currentId = _sourceSession?.SourceAppUserModelId;
            var nextId = target?.SourceAppUserModelId;

            if (ReferenceEquals(_sourceSession, target)
                || (currentId is not null && nextId is not null && currentId == nextId))
            {
                return;
            }

            DetachSourceSessionLocked();

            if (target is not null)
            {
                _sourceSession = target;
                _sourceAppId = target.SourceAppUserModelId ?? string.Empty;
                _sourceSession.MediaPropertiesChanged += OnSourceMediaPropertiesChanged;
                _sourceSession.PlaybackInfoChanged += OnSourcePlaybackInfoChanged;
                _sourceSession.TimelinePropertiesChanged += OnSourceTimelinePropertiesChanged;

                Log($"已连接到 Apple Music SMTC 会话: {_sourceAppId}");
                SyncPlaybackInfoFromSource(_sourceSession);
                SyncTimelineFromSource();
                _ = HandleMediaPropertiesAsync(_sourceSession);
            }
            else
            {
                _sourceAppId = string.Empty;
                _lastRawTrack = null;
                _lastResult = null;
                _lastPlaybackStatus = GlobalSystemMediaTransportControlsSessionPlaybackStatus.Closed;
                _proxySmtc.IsEnabled = false;
                Log("未检测到 Apple Music 会话，代理 SMTC 已暂停广播。");
                NotifyStatusChanged();
            }
        }
    }

    private void DetachSourceSessionLocked()
    {
        if (_sourceSession is null)
        {
            return;
        }

        try
        {
            _sourceSession.MediaPropertiesChanged -= OnSourceMediaPropertiesChanged;
            _sourceSession.PlaybackInfoChanged -= OnSourcePlaybackInfoChanged;
            _sourceSession.TimelinePropertiesChanged -= OnSourceTimelinePropertiesChanged;
        }
        catch
        {
            // Session may already be disposed by Windows.
        }

        _sourceSession = null;
    }

    private void OnSourceMediaPropertiesChanged(GlobalSystemMediaTransportControlsSession sender, MediaPropertiesChangedEventArgs args)
    {
        _ = HandleMediaPropertiesAsync(sender);
    }

    private void OnSourcePlaybackInfoChanged(GlobalSystemMediaTransportControlsSession sender, PlaybackInfoChangedEventArgs args)
    {
        SyncPlaybackInfoFromSource(sender);
        SyncTimelineFromSource();
    }

    private void OnSourceTimelinePropertiesChanged(GlobalSystemMediaTransportControlsSession sender, TimelinePropertiesChangedEventArgs args)
    {
        SyncTimelineFromSource();
    }

    private async Task HandleMediaPropertiesAsync(GlobalSystemMediaTransportControlsSession session, bool forceRefresh = false)
    {
        if (_disposed)
        {
            return;
        }

        GlobalSystemMediaTransportControlsSessionMediaProperties props;
        try
        {
            props = await session.TryGetMediaPropertiesAsync();
        }
        catch (Exception ex)
        {
            Log($"读取 Apple Music 媒体属性失败: {ex.Message}");
            return;
        }

        if (_disposed)
        {
            return;
        }

        TimeSpan? duration = null;
        try
        {
            var timeline = session.GetTimelineProperties();
            if (timeline is not null && timeline.EndTime > TimeSpan.Zero)
            {
                duration = timeline.EndTime;
            }
        }
        catch
        {
            // Timeline may be temporarily unavailable.
        }

        var genres = props.Genres is not null
            ? props.Genres.Where(g => !string.IsNullOrWhiteSpace(g)).ToArray()
            : Array.Empty<string>();

        var rawTrack = new RawSmtcTrack(
            props.Title ?? string.Empty,
            props.Artist ?? string.Empty,
            props.AlbumTitle ?? string.Empty,
            props.AlbumArtist ?? string.Empty,
            genres,
            duration,
            session.SourceAppUserModelId ?? string.Empty);

        var normalized = AppleMusicSmtcNormalizer.Normalize(rawTrack, _engine.Config.NormalizeAppleMusicArtistField);

        // Ignore Apple Music idle placeholder ("未在播放" / "Not Playing").
        if (IsIdlePlaceholder(normalized))
        {
            _lastRawTrack = null;
            _lastResult = null;
            _proxySmtc.IsEnabled = false;
            NotifyStatusChanged();
            return;
        }

        // Apple Music often fires MediaPropertiesChanged 2-3 times in rapid succession for the same track:
        // e.g. first with title/artist (and null or stale thumbnail), then 200-1000ms later with the new cover art.
        // Always refresh the thumbnail immediately if its content changed, without cancelling in-flight title resolution.
        var prevRaw = _lastRawTrack;
        if (!forceRefresh && prevRaw is not null)
        {
            var prevNorm = AppleMusicSmtcNormalizer.Normalize(prevRaw, _engine.Config.NormalizeAppleMusicArtistField);
            var sameTrack = string.Equals(prevNorm.Title, normalized.Title, StringComparison.Ordinal)
                            && string.Equals(prevNorm.Artist, normalized.Artist, StringComparison.Ordinal)
                            && string.Equals(prevNorm.AlbumTitle, normalized.AlbumTitle, StringComparison.Ordinal);
            if (sameTrack)
            {
                await RefreshThumbnailIfChangedAsync(props.Thumbnail).ConfigureAwait(false);

                if (!duration.HasValue && prevRaw.Duration.HasValue)
                {
                    // Duplicate event with missing duration: keep the earlier resolution running.
                    return;
                }

                if (duration.HasValue == prevRaw.Duration.HasValue)
                {
                    // Identical duplicate event (cover art already refreshed above): skip re-triggering resolution.
                    return;
                }
            }
        }

        var generation = Interlocked.Increment(ref _trackGeneration);
        var cts = new CancellationTokenSource();
        var previousCts = Interlocked.Exchange(ref _resolveCts, cts);
        try
        {
            previousCts?.Cancel();
            previousCts?.Dispose();
        }
        catch
        {
            // Ignore cancellation race.
        }

        _lastRawTrack = rawTrack;

        Log($"[SMTC] 收到曲目: title=\"{normalized.Title}\", artist=\"{normalized.Artist}\", album=\"{normalized.AlbumTitle}\", dur={(duration.HasValue ? $"{(int)duration.Value.TotalSeconds}s" : "未知")}");

        var (thumbnailRef, thumbnailHash) = await ReadThumbnailAsync(props.Thumbnail).ConfigureAwait(false);
        if (generation != Volatile.Read(ref _trackGeneration) || _disposed)
        {
            return;
        }

        _latestThumbnailRef = thumbnailRef;
        _latestThumbnailHash = thumbnailHash;

        // Publish immediately with normalized info so Lyricify reacts to track switches with zero delay.
        // Clear thumbnail if null on a new track so the previous song's cover does not linger.
        PublishToProxySmtc(
            normalized.Title,
            normalized.Artist,
            normalized.AlbumTitle,
            normalized.AlbumArtist,
            thumbnailRef,
            clearThumbnailIfNull: true);
        SyncPlaybackInfoFromSource(session);
        SyncTimelineFromSource();

        if (normalized.IsEmpty)
        {
            _lastResult = new CorrectionResult(normalized, normalized.Title, normalized.Artist, normalized.AlbumTitle, CorrectionStatus.Unchanged);
            NotifyStatusChanged();
            return;
        }

        try
        {
            var result = await _engine.ResolveAsync(rawTrack, cts.Token).ConfigureAwait(false);
            if (generation != Volatile.Read(ref _trackGeneration) || _disposed)
            {
                return;
            }

            _lastResult = result;
            if (result.WasModified)
            {
                // Use _latestThumbnailRef in case Apple Music delivered the new cover while ResolveAsync was in flight.
                PublishToProxySmtc(
                    result.EffectiveTitle,
                    result.EffectiveArtist,
                    result.EffectiveAlbumTitle,
                    result.EffectiveArtist,
                    _latestThumbnailRef,
                    clearThumbnailIfNull: false);
                Log($"[修正成功] {normalized.Title} - {normalized.Artist}  ==>  {result.EffectiveTitle} - {result.EffectiveArtist} ({result.ResolvedLanguage}, {result.Status})");
            }
            else
            {
                Log($"[保持原样] {normalized.Title} - {normalized.Artist} ({result.Status}: {result.Reason})");
            }

            NotifyStatusChanged();
        }
        catch (OperationCanceledException)
        {
            // Superseded by a newer track change.
        }
        catch (Exception ex)
        {
            Log($"解析原地区标题异常: {ex.Message}");
        }
    }

    private async Task RefreshThumbnailIfChangedAsync(IRandomAccessStreamReference? thumbnail)
    {
        if (thumbnail is null || _disposed)
        {
            return;
        }

        var (thumbRef, thumbHash) = await ReadThumbnailAsync(thumbnail).ConfigureAwait(false);
        if (thumbRef is null || _disposed)
        {
            return;
        }

        if (!string.Equals(thumbHash, _latestThumbnailHash, StringComparison.Ordinal))
        {
            _latestThumbnailRef = thumbRef;
            _latestThumbnailHash = thumbHash;
            PublishToProxySmtc(
                _publishedTitle,
                _publishedArtist,
                _publishedAlbum,
                _publishedAlbumArtist,
                thumbRef,
                clearThumbnailIfNull: false);
        }
    }

    private static async Task<(RandomAccessStreamReference? StreamRef, string? Hash)> ReadThumbnailAsync(IRandomAccessStreamReference? thumbnail)
    {
        if (thumbnail is null)
        {
            return (null, null);
        }

        try
        {
            using var sourceStream = await thumbnail.OpenReadAsync();
            using var netStream = sourceStream.AsStreamForRead();
            using var ms = new MemoryStream();
            await netStream.CopyToAsync(ms).ConfigureAwait(false);
            var bytes = ms.ToArray();
            if (bytes.Length == 0)
            {
                return (null, null);
            }

            var hash = Convert.ToHexString(SHA256.HashData(bytes));
            var winrtStream = new InMemoryRandomAccessStream();
            using (var writer = new DataWriter(winrtStream.GetOutputStreamAt(0)))
            {
                writer.WriteBytes(bytes);
                await writer.StoreAsync();
                await writer.FlushAsync();
                writer.DetachStream();
            }

            winrtStream.Seek(0);
            return (RandomAccessStreamReference.CreateFromStream(winrtStream), hash);
        }
        catch
        {
            return (null, null);
        }
    }

    private void PublishToProxySmtc(
        string title,
        string artist,
        string albumTitle,
        string albumArtist,
        RandomAccessStreamReference? thumbnail,
        bool clearThumbnailIfNull)
    {
        if (_disposed)
        {
            return;
        }

        try
        {
            _publishedTitle = title ?? string.Empty;
            _publishedArtist = artist ?? string.Empty;
            _publishedAlbum = albumTitle ?? string.Empty;
            _publishedAlbumArtist = albumArtist ?? string.Empty;

            _proxySmtc.IsEnabled = true;
            var updater = _proxySmtc.DisplayUpdater;
            updater.Type = MediaPlaybackType.Music;
            updater.MusicProperties.Title = _publishedTitle;
            updater.MusicProperties.Artist = _publishedArtist;
            updater.MusicProperties.AlbumTitle = _publishedAlbum;
            updater.MusicProperties.AlbumArtist = _publishedAlbumArtist;
            if (thumbnail is not null)
            {
                updater.Thumbnail = thumbnail;
            }
            else if (clearThumbnailIfNull)
            {
                updater.Thumbnail = null;
            }

            updater.Update();
        }
        catch (Exception ex)
        {
            Log($"更新代理 SMTC 失败: {ex.Message}");
        }
    }

    private void SyncPlaybackInfoFromSource(GlobalSystemMediaTransportControlsSession session)
    {
        if (_disposed)
        {
            return;
        }

        try
        {
            var info = session.GetPlaybackInfo();
            if (info is null)
            {
                return;
            }

            _lastPlaybackStatus = info.PlaybackStatus;
            _proxySmtc.PlaybackStatus = info.PlaybackStatus switch
            {
                GlobalSystemMediaTransportControlsSessionPlaybackStatus.Playing => MediaPlaybackStatus.Playing,
                GlobalSystemMediaTransportControlsSessionPlaybackStatus.Paused => MediaPlaybackStatus.Paused,
                GlobalSystemMediaTransportControlsSessionPlaybackStatus.Stopped => MediaPlaybackStatus.Stopped,
                GlobalSystemMediaTransportControlsSessionPlaybackStatus.Changing => MediaPlaybackStatus.Changing,
                _ => MediaPlaybackStatus.Closed
            };
            NotifyStatusChanged();
        }
        catch
        {
            // Ignore transient WinRT read failure.
        }
    }

    private void SyncTimelineFromSource()
    {
        if (_disposed)
        {
            return;
        }

        GlobalSystemMediaTransportControlsSession? session;
        lock (_sessionLock)
        {
            session = _sourceSession;
        }

        if (session is null)
        {
            return;
        }

        try
        {
            var src = session.GetTimelineProperties();
            if (src is null || src.EndTime <= TimeSpan.Zero)
            {
                return;
            }

            var position = src.Position;
            if (_lastPlaybackStatus == GlobalSystemMediaTransportControlsSessionPlaybackStatus.Playing
                && src.LastUpdatedTime > DateTimeOffset.MinValue)
            {
                var elapsed = DateTimeOffset.UtcNow - src.LastUpdatedTime;
                if (elapsed > TimeSpan.Zero && elapsed < TimeSpan.FromHours(4))
                {
                    position += elapsed;
                }
            }

            if (position < src.StartTime)
            {
                position = src.StartTime;
            }
            else if (position > src.EndTime)
            {
                position = src.EndTime;
            }

            var proxyTimeline = new SystemMediaTransportControlsTimelineProperties
            {
                StartTime = src.StartTime,
                EndTime = src.EndTime,
                MinSeekTime = src.MinSeekTime,
                MaxSeekTime = src.MaxSeekTime,
                Position = position
            };

            _proxySmtc.UpdateTimelineProperties(proxyTimeline);
        }
        catch
        {
            // Ignore transient WinRT timeline errors.
        }
    }

    private async void OnProxyButtonPressed(SystemMediaTransportControls sender, SystemMediaTransportControlsButtonPressedEventArgs args)
    {
        GlobalSystemMediaTransportControlsSession? session;
        lock (_sessionLock)
        {
            session = _sourceSession;
        }

        if (session is null)
        {
            return;
        }

        try
        {
            switch (args.Button)
            {
                case SystemMediaTransportControlsButton.Play:
                    await session.TryPlayAsync();
                    break;
                case SystemMediaTransportControlsButton.Pause:
                    await session.TryPauseAsync();
                    break;
                case SystemMediaTransportControlsButton.Next:
                    await session.TrySkipNextAsync();
                    break;
                case SystemMediaTransportControlsButton.Previous:
                    await session.TrySkipPreviousAsync();
                    break;
                case SystemMediaTransportControlsButton.Stop:
                    await session.TryStopAsync();
                    break;
            }
        }
        catch (Exception ex)
        {
            Log($"转发播放控制指令失败 ({args.Button}): {ex.Message}");
        }
    }

    private async void OnProxyPlaybackPositionChangeRequested(
        SystemMediaTransportControls sender,
        PlaybackPositionChangeRequestedEventArgs args)
    {
        GlobalSystemMediaTransportControlsSession? session;
        lock (_sessionLock)
        {
            session = _sourceSession;
        }

        if (session is null)
        {
            return;
        }

        try
        {
            await session.TryChangePlaybackPositionAsync(args.RequestedPlaybackPosition.Ticks);
        }
        catch (Exception ex)
        {
            Log($"转发进度拖动失败: {ex.Message}");
        }
    }

    private static bool IsIdlePlaceholder(RawSmtcTrack track)
    {
        if (!string.IsNullOrWhiteSpace(track.Artist))
        {
            return false;
        }

        var t = track.Title.Trim();
        return t.Length == 0
               || string.Equals(t, "未在播放", StringComparison.OrdinalIgnoreCase)
               || string.Equals(t, "Not Playing", StringComparison.OrdinalIgnoreCase)
               || string.Equals(t, "再生停止中", StringComparison.OrdinalIgnoreCase);
    }

    private static string FormatResolutionDetail(CorrectionResult? result)
    {
        if (result is null)
        {
            return "等待曲目...";
        }

        var parts = new List<string> { result.Status.ToString() };
        if (!string.IsNullOrWhiteSpace(result.ResolvedLanguage))
        {
            parts.Add(result.ResolvedLanguage);
        }

        if (!string.IsNullOrWhiteSpace(result.Isrc))
        {
            parts.Add($"ISRC={result.Isrc}");
        }

        if (!string.IsNullOrWhiteSpace(result.TrackId))
        {
            parts.Add($"ID={result.TrackId}");
        }

        if (!string.IsNullOrWhiteSpace(result.Reason))
        {
            parts.Add(result.Reason);
        }

        return string.Join(" | ", parts);
    }

    private void NotifyStatusChanged()
    {
        StatusChanged?.Invoke(GetSnapshot());
    }

    public void LogExternal(string message) => Log(message);

    private void Log(string message)
    {
        LogAdded?.Invoke($"[{DateTime.Now:HH:mm:ss}] {message}");
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        _disposed = true;
        _timelineSyncTimer.Dispose();

        lock (_sessionLock)
        {
            DetachSourceSessionLocked();
        }

        if (_sessionManager is not null)
        {
            _sessionManager.SessionsChanged -= OnSessionsChanged;
            _sessionManager.CurrentSessionChanged -= OnCurrentSessionChanged;
        }

        _proxySmtc.ButtonPressed -= OnProxyButtonPressed;
        _proxySmtc.PlaybackPositionChangeRequested -= OnProxyPlaybackPositionChangeRequested;
        _proxySmtc.IsEnabled = false;
        _mediaPlayer.Dispose();

        try
        {
            _resolveCts?.Cancel();
            _resolveCts?.Dispose();
        }
        catch
        {
            // Ignore.
        }
    }
}
