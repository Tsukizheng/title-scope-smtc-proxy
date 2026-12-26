using TitleScope.Core;
using Xunit;

namespace TitleScope.Core.Tests;

public sealed class TitleScopeCoreTests
{
    [Fact]
    public void ScopeConfig_Defaults_AllowJapaneseAndEnglishOnly()
    {
        var cfg = ScopeConfig.Defaults();
        Assert.True(cfg.IsLanguageAllowed("ja-JP"));
        Assert.True(cfg.IsLanguageAllowed("en-US"));
        Assert.False(cfg.IsLanguageAllowed("ko-KR"));
        Assert.False(cfg.IsLanguageAllowed("zh-Hans-CN"));
        Assert.False(cfg.IsLanguageAllowed("th-TH"));
    }

    [Fact]
    public void ScopeConfig_WesternRestoration_And_JapaneseLatinFallback()
    {
        Assert.True(ScopeConfig.IsConfidentEnglishSongAlias(
            "Hotel California", "Eagles", "Hotel California", "加州旅馆", "老鹰乐队"));
        Assert.True(ScopeConfig.IsConfidentEnglishSongAlias(
            "Toxic", "Britney Spears", "In The Zone", "Toxic", "布兰妮·斯皮尔斯"));

        Assert.True(ScopeConfig.IsSuspiciousJapaneseLatinFallback(
            "ja-JP", "Princess Mononoke (Original Soundtrack)", "幽灵公主动画电影原声带"));
        Assert.False(ScopeConfig.IsSuspiciousJapaneseLatinFallback(
            "ja-JP", "もののけ姫 サウンドトラック", "幽灵公主动画电影原声带"));
    }

    [Fact]
    public void ScopeConfig_JapaneseArtistRestoreAlias_AcceptsZutomayo()
    {
        Assert.True(ScopeConfig.IsConfidentJapaneseArtistRestoreAlias(
            "MILABO", "ずっと真夜中でいいのに。", "Milabo", "ZUTOMAYO"));
        Assert.True(ScopeConfig.IsConfidentJapaneseArtistRestoreAlias(
            "Dear Mr「F」", "ずっと真夜中でいいのに。", "Dear. Mr\"F\"", "ZUTOMAYO"));
    }

    [Fact]
    public void ScopeConfig_JapaneseHanProbe_ProtectsChineseAndKoreanGenres()
    {
        var cfg = ScopeConfig.Defaults();
        Assert.True(cfg.ShouldProbeJapaneseHanCandidate("停表错觉", "きのこ帝国", "Alternative", false));
        Assert.True(cfg.ShouldProbeJapaneseHanCandidate("那个夏天", "久石让", "Soundtrack", false));
        Assert.False(cfg.ShouldProbeJapaneseHanCandidate("晴天", "周杰伦", "Mandopop", false));
        Assert.False(cfg.ShouldProbeJapaneseHanCandidate("晴天", "周杰伦", "国语流行", false));
    }

    [Fact]
    public void AppleMusicSmtcNormalizer_SplitsArtistEmDashAlbum()
    {
        var raw = new RawSmtcTrack(
            "Yoru ni Kakeru",
            "YOASOBI — THE BOOK",
            "",
            "",
            [],
            TimeSpan.FromSeconds(261));

        var normalized = AppleMusicSmtcNormalizer.Normalize(raw, splitArtistAlbumDash: true);
        Assert.Equal("YOASOBI", normalized.Artist);
        Assert.Equal("THE BOOK", normalized.AlbumTitle);
        Assert.Equal("YOASOBI", normalized.AlbumArtist);
    }

    [Fact]
    public void AppleMusicSmtcNormalizer_SplitsArtistEmDashEvenWhenAlbumHasSuffixMismatch()
    {
        var raw = new RawSmtcTrack(
            "Yoru ni Kakeru",
            "YOASOBI — THE BOOK - EP",
            "THE BOOK",
            "",
            [],
            TimeSpan.FromSeconds(261));

        var normalized = AppleMusicSmtcNormalizer.Normalize(raw, splitArtistAlbumDash: true);
        Assert.Equal("YOASOBI", normalized.Artist);
        Assert.Equal("THE BOOK", normalized.AlbumTitle);
    }

    [Fact]
    public void SelectBestCandidate_MatchesCrossScriptLocalizedTitles()
    {
        var westernTrack = new RawSmtcTrack("加州旅馆", "老鹰乐队", "加州旅馆", "老鹰乐队", [], TimeSpan.FromSeconds(391));
        var westernCandidates = new List<CatalogSongInfo>
        {
            new("635770205", "Hotel California", "Eagles", "Hotel California", ["Rock"], "USEE19900012", 391376)
        };
        var matchedWestern = AppleCatalogResolver.SelectBestCandidate(westernTrack, westernCandidates);
        Assert.NotNull(matchedWestern);
        Assert.Equal("635770205", matchedWestern!.TrackId);

        var jpTrack = new RawSmtcTrack("Yoru ni Kakeru", "YOASOBI", "THE BOOK", "YOASOBI", [], TimeSpan.FromSeconds(261));
        var jpCandidates = new List<CatalogSongInfo>
        {
            new("1542614286", "夜に駆ける", "YOASOBI", "THE BOOK", ["J-Pop"], "JPXS01900001", 261000)
        };
        var matchedJp = AppleCatalogResolver.SelectBestCandidate(jpTrack, jpCandidates);
        Assert.NotNull(matchedJp);
        Assert.Equal("1542614286", matchedJp!.TrackId);
    }

    [Fact]
    public void ExtractEs256Jwt_MatchesHeaderWithOrWithoutTypField()
    {
        // Header: {"alg":"ES256","kid":"ABCDEF1234"} (no "typ":"JWT" field)
        var jwtNoTyp = "eyJhbGciOiJFUzI1NiIsImtpZCI6IkFCQ0RFRjEyMzQifQ.eyJpc3MiOiJBUFBMRV9NVVNJQyIsImlhdCI6MTcwMDAwMDAwMH0.c2lnbmF0dXJlX3BheWxvYWRfZXhhbXBsZV8xMjM0NTY";
        var js = $"const cfg={{token:\"{jwtNoTyp}\"}};";
        Assert.Equal(jwtNoTyp, AppleCatalogResolver.ExtractEs256Jwt(js));

        // Header: {"kid":"ABCDEF1234","alg":"ES256","typ":"JWT"} (reordered keys)
        var jwtReordered = "eyJraWQiOiJBQkNERUYxMjM0IiwiYWxnIjoiRVMyNTYiLCJ0eXAiOiJKV1QifQ.eyJpc3MiOiJBUFBMRV9NVVNJQyIsImlhdCI6MTcwMDAwMDAwMH0.c2lnbmF0dXJlX3BheWxvYWRfZXhhbXBsZV8xMjM0NTY";
        Assert.Equal(jwtReordered, AppleCatalogResolver.ExtractEs256Jwt($"var t='{jwtReordered}';"));
    }

    [Fact]
    public async Task Engine_ResolvesJapaneseRomaji_AndHitsCache()
    {
        var fakeResolver = new FakeCatalogResolver(
            accountSong: new CatalogSongInfo("1542614286", "Yoru ni Kakeru", "YOASOBI", "THE BOOK", ["J-Pop"], "JPXS01900001", 261000),
            localizedByLang: new Dictionary<string, CatalogSongInfo>
            {
                ["ja-JP"] = new("1542614286", "夜に駆ける", "YOASOBI", "THE BOOK", ["J-Pop"], "JPXS01900001", 261000)
            });

        var engine = new TitleCorrectionEngine(ScopeConfig.Defaults(), new TitleCorrectionCache(), fakeResolver);
        var raw = new RawSmtcTrack("Yoru ni Kakeru", "YOASOBI — THE BOOK", "", "", [], TimeSpan.FromSeconds(261));

        var first = await engine.ResolveAsync(raw);
        Assert.Equal(CorrectionStatus.Resolved, first.Status);
        Assert.Equal("夜に駆ける", first.EffectiveTitle);
        Assert.Equal("YOASOBI", first.EffectiveArtist);
        Assert.Equal("ja-JP", first.ResolvedLanguage);
        Assert.Equal(1, fakeResolver.SearchCalls);

        var second = await engine.ResolveAsync(raw);
        Assert.Equal(CorrectionStatus.CacheHit, second.Status);
        Assert.Equal("夜に駆ける", second.EffectiveTitle);
        Assert.Equal(1, fakeResolver.SearchCalls);
    }

    [Fact]
    public async Task Engine_RestoresJapaneseHanTitle_WithJpIsrc()
    {
        var fakeResolver = new FakeCatalogResolver(
            accountSong: new CatalogSongInfo("1440850001", "停表错觉", "きのこ帝国", "フェイクワールドワンダーランド", ["Alternative"], "JPPO01401234", 240000),
            localizedByLang: new Dictionary<string, CatalogSongInfo>
            {
                ["ja-JP"] = new("1440850001", "クロノスタシス", "きのこ帝国", "フェイクワールドワンダーランド", ["Alternative"], "JPPO01401234", 240000)
            });

        var engine = new TitleCorrectionEngine(ScopeConfig.Defaults(), new TitleCorrectionCache(), fakeResolver);
        var raw = new RawSmtcTrack("停表错觉", "きのこ帝国", "フェイクワールドワンダーランド", "きのこ帝国", [], TimeSpan.FromSeconds(240));

        var result = await engine.ResolveAsync(raw);
        Assert.Equal(CorrectionStatus.Resolved, result.Status);
        Assert.Equal("クロノスタシス", result.EffectiveTitle);
    }

    [Fact]
    public async Task Engine_RestoresWesternChineseLocalizedTrack_ToEnglish()
    {
        var fakeResolver = new FakeCatalogResolver(
            accountSong: new CatalogSongInfo("635770205", "加州旅馆", "老鹰乐队", "加州旅馆", ["Rock"], "USEE19900012", 391000),
            localizedByLang: new Dictionary<string, CatalogSongInfo>
            {
                ["en-US"] = new("635770205", "Hotel California", "Eagles", "Hotel California", ["Rock"], "USEE19900012", 391000)
            });

        var engine = new TitleCorrectionEngine(ScopeConfig.Defaults(), new TitleCorrectionCache(), fakeResolver);
        var raw = new RawSmtcTrack("加州旅馆", "老鹰乐队", "加州旅馆", "老鹰乐队", [], TimeSpan.FromSeconds(391));

        var result = await engine.ResolveAsync(raw);
        Assert.Equal(CorrectionStatus.Resolved, result.Status);
        Assert.Equal("Hotel California", result.EffectiveTitle);
        Assert.Equal("Eagles", result.EffectiveArtist);
        Assert.Equal("en-US", result.ResolvedLanguage);
    }

    [Fact]
    public async Task Engine_BlocksConflictingEnglishAlias_ForKnownJapaneseArtist()
    {
        var cache = new TitleCorrectionCache();
        cache.RememberArtistLanguage("Joe Hisaishi", "ja-JP");
        // Attempt to overwrite with en-US must be ignored.
        cache.RememberArtistLanguage("Joe Hisaishi", "en-US");
        Assert.Equal("ja-JP", cache.GetArtistLanguage("Joe Hisaishi"));

        var fakeResolver = new FakeCatalogResolver(
            accountSong: new CatalogSongInfo("999001", "幽灵公主", "Joe Hisaishi", "幽灵公主", ["Soundtrack"], "USABC1234567", 200000),
            localizedByLang: new Dictionary<string, CatalogSongInfo>
            {
                ["en-US"] = new("999001", "Princess Mononoke", "Joe Hisaishi", "Princess Mononoke", ["Soundtrack"], "USABC1234567", 200000)
            });

        var engine = new TitleCorrectionEngine(ScopeConfig.Defaults(), cache, fakeResolver);
        var raw = new RawSmtcTrack("幽灵公主", "Joe Hisaishi", "幽灵公主", "Joe Hisaishi", [], TimeSpan.FromSeconds(200));

        var result = await engine.ResolveAsync(raw);
        Assert.Equal(CorrectionStatus.FilteredOut, result.Status);
        Assert.Equal("幽灵公主", result.EffectiveTitle);
    }

    [Fact]
    public async Task Engine_PrefersJapaneseOverEnglish_ForRomajiTrackWithChineseArtistNameNoIsrc()
    {
        var fakeResolver = new FakeCatalogResolver(
            accountSong: new CatalogSongInfo("1465208771", "Tabun Kaze", "sakanaction", "834.194", ["Rock"], null, 273000),
            localizedByLang: new Dictionary<string, CatalogSongInfo>
            {
                ["en-US"] = new("1465208771", "Tabun Kaze", "sakanaction", "834.194", ["Rock"], null, 273000),
                ["ja-JP"] = new("1465208771", "多分、風。", "サカナクション", "834.194", ["Rock"], null, 273000)
            });

        var engine = new TitleCorrectionEngine(ScopeConfig.Defaults(), new TitleCorrectionCache(), fakeResolver);
        var raw = new RawSmtcTrack("Tabun Kaze", "鱼韵", "834.194", "鱼韵", [], TimeSpan.FromSeconds(273));

        var result = await engine.ResolveAsync(raw);
        Assert.Equal(CorrectionStatus.Resolved, result.Status);
        Assert.Equal("多分、風。", result.EffectiveTitle);
        Assert.Equal("サカナクション", result.EffectiveArtist);
        Assert.Equal("ja-JP", result.ResolvedLanguage);
    }

    [Fact]
    public async Task Engine_RestoresChineseLocalizedJapaneseArtist_WhenTitleAlreadyHasKana()
    {
        var fakeResolver = new FakeCatalogResolver(
            accountSong: new CatalogSongInfo("1479620001", "イエスタデイ", "Official胡子男dism", "Traveler", ["J-Pop"], "JPPC01901234", 299000),
            localizedByLang: new Dictionary<string, CatalogSongInfo>
            {
                ["ja-JP"] = new("1479620001", "イエスタデイ", "Official髭男dism", "Traveler", ["J-Pop"], "JPPC01901234", 299000)
            });

        var engine = new TitleCorrectionEngine(ScopeConfig.Defaults(), new TitleCorrectionCache(), fakeResolver);
        var raw = new RawSmtcTrack("イエスタデイ", "Official胡子男dism", "Traveler", "Official胡子男dism", [], TimeSpan.FromSeconds(299));

        var result = await engine.ResolveAsync(raw);
        Assert.Equal(CorrectionStatus.Resolved, result.Status);
        Assert.Equal("イエスタデイ", result.EffectiveTitle);
        Assert.Equal("Official髭男dism", result.EffectiveArtist);
        Assert.Equal("ja-JP", result.ResolvedLanguage);
    }

    [Fact]
    public async Task Engine_ResolvesAnimeGenreTrackWithJpIsrc_AndChineseArtistName()
    {
        var fakeResolver = new FakeCatalogResolver(
            accountSong: new CatalogSongInfo("1648858414", "心臓", "蓝井艾露", "心臓 - EP", ["动画", "音乐"], "JPU902202697", 214000),
            localizedByLang: new Dictionary<string, CatalogSongInfo>
            {
                ["ja-JP"] = new("1648858414", "心臓", "藍井エイル", "心臓 - EP", ["アニメ", "ミュージック"], "JPU902202697", 214000)
            });

        var engine = new TitleCorrectionEngine(ScopeConfig.Defaults(), new TitleCorrectionCache(), fakeResolver);
        var raw = new RawSmtcTrack("心臓", "蓝井艾露", "心臓 - EP", "蓝井艾露", [], TimeSpan.FromSeconds(214));

        var result = await engine.ResolveAsync(raw);
        Assert.Equal(CorrectionStatus.Resolved, result.Status);
        Assert.Equal("心臓", result.EffectiveTitle);
        Assert.Equal("藍井エイル", result.EffectiveArtist);
        Assert.Equal("ja-JP", result.ResolvedLanguage);
    }

    [Fact]
    public void ScopeConfig_DetectsConflictingRegionalEvidence_AndExpandedGenres()
    {
        var cfg = ScopeConfig.Defaults();
        Assert.True(ScopeConfig.HasConflictingRegionalEvidence(["J-Pop"], ["KRABC2400001"]));
        Assert.True(ScopeConfig.HasConflictingRegionalEvidence(["Latin Pop"], ["USABC2400001"]));
        Assert.True(ScopeConfig.HasConflictingRegionalEvidence(["Britpop"], ["GBABC2400001"]));
        Assert.False(ScopeConfig.HasConflictingRegionalEvidence(["J-Rock", "アニメ"], ["JPPO02000001"]));

        Assert.Null(cfg.InferOriginalLanguage(["J-Pop"], ["KRABC2400001"]));
        Assert.Null(cfg.InferOriginalLanguage(["Latin Pop"], ["USABC2400001"]));
        Assert.Equal("ja-JP", cfg.InferOriginalLanguage(["J-Rock"], null));
        Assert.Equal("ja-JP", cfg.InferOriginalLanguage(["歌謡曲"], null));
    }

    [Fact]
    public void DisambiguateIsrcCandidates_PrefersMatchingAlbumAndNativeScriptWithin15s()
    {
        var accountSong = new CatalogSongInfo("100", "那个夏天", "久石让", "千与千寻", ["动画"], "JPTK00100001", 190000);
        var candidates = new List<CatalogSongInfo>
        {
            new("201", "One Summer's Day", "Joe Hisaishi", "Spirited Away", ["Soundtrack"], "JPTK00100001", 190000),
            new("202", "あの夏へ", "久石譲", "ベストアルバム", ["アニメ"], "JPTK00100001", 230000),
            new("203", "あの夏へ", "久石譲", "千と千尋の神隠し", ["アニメ"], "JPTK00100001", 198000)
        };

        var picked = AppleCatalogResolver.DisambiguateIsrcCandidates(accountSong, "ja-JP", candidates);
        Assert.NotNull(picked);
        Assert.Equal("203", picked!.TrackId);
        Assert.Equal("あの夏へ", picked.Title);
    }

    [Fact]
    public async Task Engine_NegativeCache_AvoidsDuplicateLookups_AndClearsOnConfigChange()
    {
        var fakeResolver = new FakeCatalogResolver(
            accountSong: new CatalogSongInfo("777", "Despacito", "Luis Fonsi", "Vida", ["Latin Pop"], "USUM71607007", 229000),
            localizedByLang: new Dictionary<string, CatalogSongInfo>());

        var engine = new TitleCorrectionEngine(ScopeConfig.Defaults(), new TitleCorrectionCache(), fakeResolver);
        var raw = new RawSmtcTrack("Despacito", "Luis Fonsi", "Vida", "Luis Fonsi", [], TimeSpan.FromSeconds(229));

        var r1 = await engine.ResolveAsync(raw);
        Assert.Equal(CorrectionStatus.SkippedByPolicy, r1.Status);
        Assert.Equal(1, fakeResolver.SearchCalls);

        // Second call should hit negative cache without calling resolver again.
        var r2 = await engine.ResolveAsync(raw);
        Assert.Equal(CorrectionStatus.SkippedByPolicy, r2.Status);
        Assert.Contains("NegativeCache", r2.Reason);
        Assert.Equal(1, fakeResolver.SearchCalls);

        // Updating config clears negative cache.
        engine.UpdateConfig(ScopeConfig.Defaults());
        var r3 = await engine.ResolveAsync(raw);
        Assert.Equal(2, fakeResolver.SearchCalls);
    }

    [Fact]
    public void Cache_PrunesDisallowedLanguages_WhenConfigChanges()
    {
        var cache = new TitleCorrectionCache();
        cache.PutTrack("k1", new ResolvedTrackAlias("ja-JP", "夜に駆ける", "YOASOBI", "THE BOOK"));
        cache.PutTrack("k2", new ResolvedTrackAlias("ko-KR", "밤편지", "아이유", "Palette"));

        var cfg = ScopeConfig.Defaults() with { AllowKorean = false, FilterCachedAliases = true };
        var removed = cache.PruneDisallowed(cfg);

        Assert.Equal(1, removed);
        Assert.True(cache.TryGetTrack("k1", out _));
        Assert.False(cache.TryGetTrack("k2", out _));
    }

    private sealed class FakeCatalogResolver(
        CatalogSongInfo? accountSong,
        Dictionary<string, CatalogSongInfo> localizedByLang) : IAppleCatalogResolver
    {
        public int SearchCalls { get; private set; }

        public Task<CatalogSongInfo?> FindAccountCatalogSongAsync(
            RawSmtcTrack track,
            ScopeConfig config,
            CancellationToken cancellationToken = default)
        {
            SearchCalls++;
            return Task.FromResult(accountSong);
        }

        public Task<CatalogSongInfo?> FetchLocalizedSongAsync(
            CatalogSongInfo song,
            string targetLanguage,
            ScopeConfig config,
            CancellationToken cancellationToken = default)
        {
            localizedByLang.TryGetValue(targetLanguage, out var found);
            return Task.FromResult(found);
        }
    }
}
