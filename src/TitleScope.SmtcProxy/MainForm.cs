using TitleScope.Core;

namespace TitleScope.SmtcProxy;

internal sealed class MainForm : Form
{
    private readonly string _dataDirectory;
    private readonly SmtcProxyService _service;
    private ScopeConfig _config;
    private bool _isLoadingUi;
    private bool _allowRealClose;

    private readonly NotifyIcon _trayIcon;
    private readonly Label _lblConnection;
    private readonly Label _lblRawTrack;
    private readonly Label _lblEffectiveTrack;
    private readonly Label _lblDetail;
    private readonly Label _lblCacheStats;

    private readonly CheckBox _chkJapanese;
    private readonly CheckBox _chkEnglish;
    private readonly CheckBox _chkKorean;
    private readonly CheckBox _chkChinese;
    private readonly CheckBox _chkOtherNonLatin;

    private readonly CheckBox _chkRomajiOnly;
    private readonly CheckBox _chkRestoreJapaneseHan;
    private readonly CheckBox _chkFilterCached;
    private readonly CheckBox _chkNormalizeArtist;
    private readonly CheckBox _chkUseWebCatalogApi;
    private readonly CheckBox _chkStartMinimized;
    private readonly CheckBox _chkAutoStart;

    private readonly ComboBox _cmbStorefront;
    private readonly TextBox _txtLog;

    public MainForm(string dataDirectory, ScopeConfig initialConfig, SmtcProxyService service)
    {
        _dataDirectory = dataDirectory;
        _config = initialConfig;
        _service = service;

        Text = "TitleScope SMTC Proxy — Apple Music 原地区标题代理";
        AutoScaleDimensions = new SizeF(96F, 96F);
        AutoScaleMode = AutoScaleMode.Dpi;
        StartPosition = FormStartPosition.CenterScreen;
        Font = new Font("Microsoft YaHei UI", 9.5F, FontStyle.Regular, GraphicsUnit.Point);

        var scaledDefault = LogicalToDeviceUnits(new Size(980, 720));
        var scaledMin = LogicalToDeviceUnits(new Size(840, 620));
        var workArea = Screen.PrimaryScreen?.WorkingArea ?? new Rectangle(0, 0, 1920, 1080);
        var maxW = (int)(workArea.Width * 0.92);
        var maxH = (int)(workArea.Height * 0.90);
        ClientSize = new Size(Math.Min(scaledDefault.Width, maxW), Math.Min(scaledDefault.Height, maxH));
        MinimumSize = new Size(Math.Min(scaledMin.Width, maxW), Math.Min(scaledMin.Height, maxH));

        var root = new TableLayoutPanel
        {
            Dock = DockStyle.Fill,
            ColumnCount = 1,
            RowCount = 4,
            Padding = new Padding(12)
        };
        root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        root.RowStyles.Add(new RowStyle(SizeType.Percent, 100F));
        Controls.Add(root);

        // 1. Live Status Group
        var statusGroup = new GroupBox
        {
            Text = "实时 SMTC 代理状态（在 Lyricify 等歌词软件中选择 TitleScopeSmtcProxy 会话）",
            Dock = DockStyle.Fill,
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            Padding = new Padding(10)
        };
        var statusTable = new TableLayoutPanel
        {
            Dock = DockStyle.Fill,
            ColumnCount = 2,
            AutoSize = true
        };
        statusTable.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        statusTable.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100F));

        _lblConnection = CreateValueLabel("正在初始化...");
        _lblRawTrack = CreateValueLabel("—");
        _lblEffectiveTrack = CreateValueLabel("—", bold: true);
        _lblDetail = CreateValueLabel("等待曲目...");
        _lblCacheStats = CreateValueLabel("0 条曲目 / 0 位艺人");

        AddStatusRow(statusTable, 0, "连接状态：", _lblConnection);
        AddStatusRow(statusTable, 1, "原始 SMTC：", _lblRawTrack);
        AddStatusRow(statusTable, 2, "代理输出：", _lblEffectiveTrack);
        AddStatusRow(statusTable, 3, "解析详情：", _lblDetail);
        AddStatusRow(statusTable, 4, "本地缓存：", _lblCacheStats);

        var btnPanel = new FlowLayoutPanel
        {
            Dock = DockStyle.Fill,
            AutoSize = true,
            FlowDirection = FlowDirection.LeftToRight,
            Margin = new Padding(0, 6, 0, 0)
        };
        var btnRefresh = new Button { Text = "重新解析当前曲目", AutoSize = true, Padding = new Padding(8, 3, 8, 3) };
        btnRefresh.Click += (_, _) => _ = _service.ForceRefreshCurrentTrackAsync();

        var btnClearCache = new Button { Text = "清空本地缓存", AutoSize = true, Padding = new Padding(8, 3, 8, 3) };
        btnClearCache.Click += (_, _) => _service.ClearCacheAndRefresh();

        var btnOpenDir = new Button { Text = "打开配置目录", AutoSize = true, Padding = new Padding(8, 3, 8, 3) };
        btnOpenDir.Click += (_, _) => OpenDataDirectory();

        btnPanel.Controls.AddRange([btnRefresh, btnClearCache, btnOpenDir]);
        statusTable.Controls.Add(btnPanel, 1, 5);
        statusGroup.Controls.Add(statusTable);
        root.Controls.Add(statusGroup, 0, 0);

        // 2. Language Scope Group
        var langGroup = new GroupBox
        {
            Text = "原地区修正语言白名单",
            Dock = DockStyle.Fill,
            AutoSize = true,
            Padding = new Padding(10)
        };
        var langFlow = new FlowLayoutPanel
        {
            Dock = DockStyle.Fill,
            AutoSize = true,
            WrapContents = true
        };
        _chkJapanese = CreateConfigCheckBox("日语 (ja-JP)");
        _chkEnglish = CreateConfigCheckBox("欧美英文原名 (en-US)");
        _chkKorean = CreateConfigCheckBox("韩语 (ko-KR)");
        _chkChinese = CreateConfigCheckBox("中文 / 华语 (zh-Hans-CN)");
        _chkOtherNonLatin = CreateConfigCheckBox("其他非拉丁语系");
        langFlow.Controls.AddRange([_chkJapanese, _chkEnglish, _chkKorean, _chkChinese, _chkOtherNonLatin]);
        langGroup.Controls.Add(langFlow);
        root.Controls.Add(langGroup, 0, 1);

        // 3. Policy & Windows Options Group
        var policyGroup = new GroupBox
        {
            Text = "触发策略与 Windows 代理设置",
            Dock = DockStyle.Fill,
            AutoSize = true,
            Padding = new Padding(10)
        };
        var policyTable = new TableLayoutPanel
        {
            Dock = DockStyle.Fill,
            ColumnCount = 2,
            AutoSize = true
        };
        policyTable.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 50F));
        policyTable.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 50F));

        _chkRomajiOnly = CreateConfigCheckBox("仅修正罗马音 / 拉丁标题");
        _chkRestoreJapaneseHan = CreateConfigCheckBox("还原日语中文译名（如停表错觉/那个夏天）");
        _chkFilterCached = CreateConfigCheckBox("过滤已缓存的非白名单结果");
        _chkNormalizeArtist = CreateConfigCheckBox("拆分 Apple Music「艺人 — 专辑」字段");
        _chkUseWebCatalogApi = CreateConfigCheckBox("启用 Apple Music 网页目录 API（获取 ISRC）");
        _chkStartMinimized = CreateConfigCheckBox("启动时最小化到托盘");
        _chkAutoStart = CreateConfigCheckBox("开机自动启动");

        var sfPanel = new FlowLayoutPanel { AutoSize = true, FlowDirection = FlowDirection.LeftToRight, Margin = new Padding(3, 4, 3, 2) };
        sfPanel.Controls.Add(new Label { Text = "账号地区（Storefront）：", AutoSize = true, Margin = new Padding(0, 5, 4, 0) });
        _cmbStorefront = new ComboBox
        {
            DropDownStyle = ComboBoxStyle.DropDownList,
            Width = 90
        };
        _cmbStorefront.Items.AddRange(["cn", "hk", "tw", "us", "jp", "kr", "gb"]);
        _cmbStorefront.SelectedIndexChanged += (_, _) => OnConfigControlChanged();
        sfPanel.Controls.Add(_cmbStorefront);

        policyTable.Controls.Add(_chkRomajiOnly, 0, 0);
        policyTable.Controls.Add(_chkRestoreJapaneseHan, 1, 0);
        policyTable.Controls.Add(_chkFilterCached, 0, 1);
        policyTable.Controls.Add(_chkNormalizeArtist, 1, 1);
        policyTable.Controls.Add(_chkUseWebCatalogApi, 0, 2);
        policyTable.Controls.Add(sfPanel, 1, 2);
        policyTable.Controls.Add(_chkStartMinimized, 0, 3);
        policyTable.Controls.Add(_chkAutoStart, 1, 3);

        policyGroup.Controls.Add(policyTable);
        root.Controls.Add(policyGroup, 0, 2);

        // 4. Diagnostic Log Group
        var logGroup = new GroupBox
        {
            Text = "运行日志",
            Dock = DockStyle.Fill,
            Padding = new Padding(8)
        };
        _txtLog = new TextBox
        {
            Dock = DockStyle.Fill,
            Multiline = true,
            ReadOnly = true,
            ScrollBars = ScrollBars.Vertical,
            Font = new Font("Consolas", 9F, FontStyle.Regular, GraphicsUnit.Point),
            BackColor = SystemColors.Window
        };
        logGroup.Controls.Add(_txtLog);
        root.Controls.Add(logGroup, 0, 3);

        // System Tray Icon
        var trayMenu = new ContextMenuStrip();
        trayMenu.Items.Add("打开主窗口", null, (_, _) => ShowAndActivate());
        trayMenu.Items.Add("重新解析当前曲目", null, (_, _) => _ = _service.ForceRefreshCurrentTrackAsync());
        trayMenu.Items.Add("清空本地缓存", null, (_, _) => _service.ClearCacheAndRefresh());
        trayMenu.Items.Add(new ToolStripSeparator());
        trayMenu.Items.Add("退出", null, (_, _) => ExitApplication());

        _trayIcon = new NotifyIcon
        {
            Icon = SystemIcons.Application,
            Text = "TitleScope SMTC Proxy",
            ContextMenuStrip = trayMenu,
            Visible = true
        };
        _trayIcon.DoubleClick += (_, _) => ShowAndActivate();

        LoadConfigToControls(_config);

        _service.StatusChanged += snapshot => SafeUiInvoke(() => UpdateStatusView(snapshot));
        _service.LogAdded += line => SafeUiInvoke(() => AppendLog(line));

        Load += async (_, _) =>
        {
            try
            {
                await _service.StartAsync();
            }
            catch (Exception ex)
            {
                AppendLog($"[错误] 启动 SMTC 代理服务失败: {ex.Message}");
            }
        };
    }

    private void SafeUiInvoke(Action action)
    {
        if (IsDisposed || Disposing || !IsHandleCreated)
        {
            return;
        }

        try
        {
            BeginInvoke(action);
        }
        catch (ObjectDisposedException)
        {
        }
        catch (InvalidOperationException)
        {
        }
    }

    protected override void OnFormClosing(FormClosingEventArgs e)
    {
        if (!_allowRealClose && e.CloseReason == CloseReason.UserClosing)
        {
            e.Cancel = true;
            Hide();
            return;
        }

        _trayIcon.Visible = false;
        _trayIcon.Dispose();
        _service.Dispose();
        base.OnFormClosing(e);
    }

    private void ShowAndActivate()
    {
        Show();
        WindowState = FormWindowState.Normal;
        Activate();
    }

    private void ExitApplication()
    {
        _allowRealClose = true;
        Close();
    }

    private void LoadConfigToControls(ScopeConfig config)
    {
        _isLoadingUi = true;
        try
        {
            _chkJapanese.Checked = config.AllowJapanese;
            _chkEnglish.Checked = config.AllowEnglish;
            _chkKorean.Checked = config.AllowKorean;
            _chkChinese.Checked = config.AllowChinese;
            _chkOtherNonLatin.Checked = config.AllowOtherNonLatin;

            _chkRomajiOnly.Checked = config.RomajiOnly;
            _chkRestoreJapaneseHan.Checked = config.RestoreJapaneseHanTitles;
            _chkFilterCached.Checked = config.FilterCachedAliases;
            _chkNormalizeArtist.Checked = config.NormalizeAppleMusicArtistField;
            _chkUseWebCatalogApi.Checked = config.EnableAppleMusicWebCatalogApi;
            _chkStartMinimized.Checked = config.StartMinimized;
            _chkAutoStart.Checked = config.AutoStartWithWindows;

            var sf = config.GetNormalizedStorefront();
            var idx = _cmbStorefront.Items.IndexOf(sf);
            _cmbStorefront.SelectedIndex = idx >= 0 ? idx : 0;
        }
        finally
        {
            _isLoadingUi = false;
        }
    }

    private void OnConfigControlChanged()
    {
        if (_isLoadingUi)
        {
            return;
        }

        var next = _config with
        {
            AllowJapanese = _chkJapanese.Checked,
            AllowEnglish = _chkEnglish.Checked,
            AllowKorean = _chkKorean.Checked,
            AllowChinese = _chkChinese.Checked,
            AllowOtherNonLatin = _chkOtherNonLatin.Checked,
            RomajiOnly = _chkRomajiOnly.Checked,
            RestoreJapaneseHanTitles = _chkRestoreJapaneseHan.Checked,
            FilterCachedAliases = _chkFilterCached.Checked,
            NormalizeAppleMusicArtistField = _chkNormalizeArtist.Checked,
            EnableAppleMusicWebCatalogApi = _chkUseWebCatalogApi.Checked,
            AccountStorefront = _cmbStorefront.SelectedItem?.ToString() ?? "cn",
            StartMinimized = _chkStartMinimized.Checked,
            AutoStartWithWindows = _chkAutoStart.Checked
        };

        _config = next;
        try
        {
            ScopeConfig.Save(_dataDirectory, next);
            StartupHelper.SetAutoStart(next.AutoStartWithWindows);
        }
        catch (Exception ex)
        {
            AppendLog($"[警告] 保存配置失败: {ex.Message}");
        }

        _service.ApplyUpdatedConfig(next);
    }

    private void UpdateStatusView(ProxyStatusSnapshot snapshot)
    {
        _lblConnection.Text = snapshot.ConnectedToAppleMusic
            ? $"已连接 ({snapshot.PlaybackStateText}) — {snapshot.SourceAppId}"
            : "等待 Apple Music 播放...";
        _lblRawTrack.Text = FormatTrack(snapshot.RawTitle, snapshot.RawArtist, snapshot.RawAlbum);
        _lblEffectiveTrack.Text = FormatTrack(snapshot.EffectiveTitle, snapshot.EffectiveArtist, snapshot.EffectiveAlbum);
        _lblDetail.Text = snapshot.ResolutionDetail;
        _lblCacheStats.Text = $"{snapshot.CacheTrackCount} 条曲目 / {snapshot.CacheArtistCount} 位艺人";
    }

    private void AppendLog(string line)
    {
        if (_txtLog.TextLength > 30000)
        {
            _txtLog.Text = _txtLog.Text[^15000..];
        }

        _txtLog.AppendText(line + Environment.NewLine);
    }

    private void OpenDataDirectory()
    {
        try
        {
            Directory.CreateDirectory(_dataDirectory);
            System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo
            {
                FileName = _dataDirectory,
                UseShellExecute = true
            });
        }
        catch (Exception ex)
        {
            AppendLog($"[警告] 打开目录失败: {ex.Message}");
        }
    }

    private static string FormatTrack(string title, string artist, string album)
    {
        if (string.IsNullOrWhiteSpace(title) && string.IsNullOrWhiteSpace(artist))
        {
            return "—";
        }

        return string.IsNullOrWhiteSpace(album)
            ? $"{title} — {artist}"
            : $"{title} — {artist}  [{album}]";
    }

    private CheckBox CreateConfigCheckBox(string text)
    {
        var chk = new CheckBox
        {
            Text = text,
            AutoSize = true,
            Margin = new Padding(4, 4, 14, 4)
        };
        chk.CheckedChanged += (_, _) => OnConfigControlChanged();
        return chk;
    }

    private static Label CreateValueLabel(string text, bool bold = false) =>
        new()
        {
            Text = text,
            Dock = DockStyle.Fill,
            AutoSize = true,
            AutoEllipsis = true,
            Margin = new Padding(0, 3, 0, 3),
            Font = bold
                ? new Font("Microsoft YaHei UI", 9.5F, FontStyle.Bold, GraphicsUnit.Point)
                : new Font("Microsoft YaHei UI", 9.5F, FontStyle.Regular, GraphicsUnit.Point)
        };

    private static void AddStatusRow(TableLayoutPanel table, int row, string caption, Control valueControl)
    {
        table.Controls.Add(new Label
        {
            Text = caption,
            AutoSize = true,
            Margin = new Padding(0, 3, 6, 3),
            ForeColor = SystemColors.GrayText
        }, 0, row);
        table.Controls.Add(valueControl, 1, row);
    }
}
