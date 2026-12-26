using TitleScope.Core;

namespace TitleScope.SmtcProxy;

internal static class Program
{
    [STAThread]
    private static void Main(string[] args)
    {
        using var mutex = new Mutex(initiallyOwned: true, name: "Local\\TitleScopeSmtcProxy_SingleInstance", out var createdNew);
        if (!createdNew)
        {
            MessageBox.Show(
                "TitleScope SMTC Proxy 已在运行中，请在系统托盘图标中查看。",
                "TitleScope SMTC Proxy",
                MessageBoxButtons.OK,
                MessageBoxIcon.Information);
            return;
        }

        ApplicationConfiguration.Initialize();

        var dataDirectory = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "TitleScopeSmtcProxy");
        Directory.CreateDirectory(dataDirectory);

        var config = ScopeConfig.Load(dataDirectory);
        var cache = new TitleCorrectionCache(dataDirectory);
        var resolver = new AppleCatalogResolver();
        var engine = new TitleCorrectionEngine(config, cache, resolver);
        var service = new SmtcProxyService(engine);
        resolver.DiagnosticLog += service.LogExternal;

        var form = new MainForm(dataDirectory, config, service);
        var startMinimized = config.StartMinimized
                             || args.Any(a => string.Equals(a, "--minimized", StringComparison.OrdinalIgnoreCase));

        if (startMinimized)
        {
            form.WindowState = FormWindowState.Minimized;
            form.ShowInTaskbar = false;
            form.Load += (_, _) =>
            {
                form.Hide();
                form.ShowInTaskbar = true;
            };
        }

        Application.Run(form);
    }
}
