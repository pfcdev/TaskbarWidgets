using System.Diagnostics;
using System.Net;
using System.Net.Http.Json;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace TaskbarWidgets.Loader.Core;

internal sealed partial class TelemetryReporter
{
    private static readonly JsonSerializerOptions JsonOptions = new(JsonSerializerDefaults.Web);
    private static readonly string Root = Path.Combine(AppPaths.UserDataDirectory, "Telemetry");
    private static readonly string ChoicePath = Path.Combine(Root, "consent.json");
    private static readonly string DraftPath = Path.Combine(Root, "draft.json");
    private static readonly string QueuePath = Path.Combine(Root, "Pending");
    private static readonly string ConfigPath = Path.Combine(AppPaths.DataDirectory, "config.json");
    private static readonly Uri Endpoint = new($"{CommunityWidgetUpdateChecker.LibraryBaseUrl}/api.php?action=telemetry");
    private static readonly TimeSpan ReportInterval = TimeSpan.FromHours(1);
    private static readonly TimeSpan RetryInterval = TimeSpan.FromMinutes(10);
    private static readonly HttpClient Client = new(new HttpClientHandler { AllowAutoRedirect = false })
    {
        Timeout = TimeSpan.FromSeconds(8),
    };
    internal static TelemetryReporter Instance { get; } = new();

    private readonly object _gate = new();
    private string? _installationId;
    private Report? _report;
    private DateTimeOffset _sendAfter;
    private long _lastSample;
    private TimeSpan _lastCpu;
    private bool _checkedConsent;

    internal static bool NeedsConsent => !File.Exists(ChoicePath);

    internal async Task RunAsync(Func<bool> runtimeEnabled, CancellationToken cancellationToken)
    {
        using var process = Process.GetCurrentProcess();
        using var timer = new PeriodicTimer(TimeSpan.FromSeconds(5));
        try
        {
            do
            {
                try
                {
                    lock (_gate)
                    {
                        Sample(process, runtimeEnabled());
                    }
                    await SendPendingAsync(cancellationToken);
                }
                catch (Exception error) when (error is not OperationCanceledException || !cancellationToken.IsCancellationRequested)
                {
                    Trace.WriteLine($"Taskbar Widgets telemetry: {error.GetType().Name}");
                }
            } while (await timer.WaitForNextTickAsync(cancellationToken));
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            // The draft was saved after the most recent sample.
        }
    }

    internal void RecordError(string component, Exception exception)
    {
        if (!WidgetIdPattern().IsMatch(component) || ReadInstallationId() is null) return;
        try
        {
            var kind = SafeCodeName(exception.GetType().FullName, 100);
            var appAssembly = typeof(TelemetryReporter).Assembly;
            var method = new StackTrace(exception, false).GetFrames()
                .Select(frame => frame.GetMethod())
                .FirstOrDefault(candidate => candidate?.DeclaringType?.Assembly == appAssembly);
            var site = method is null ? "" : SafeCodeName($"{method.DeclaringType?.FullName}.{method.Name}", 180);
            RecordFault(component, kind, site);
        }
        catch (Exception)
        {
            // Reporting is independent of application error handling.
        }
    }

    internal void RecordSettingsError(string? kind)
    {
        if (kind is "ScriptError" or "UnhandledRejection" or "NativePanic") RecordFault("settings", kind, "");
    }

    private void RecordFault(string component, string kind, string site)
    {
        try
        {
            lock (_gate)
            {
                RefreshConsent();
                if (_installationId is null) return;
                var report = CurrentReport(DateTimeOffset.UtcNow);
                var error = report.Errors.Find(entry => entry.Component == component && entry.Kind == kind && entry.CallSite == site);
                if (error is not null)
                {
                    error.Count = Math.Min(10_000, error.Count + 1);
                }
                else if (report.Errors.Count < 40)
                {
                    report.Errors.Add(new ErrorEntry { Component = component, Kind = kind, CallSite = site, Count = 1 });
                }
                AtomicJson.Write(DraftPath, report, JsonOptions);
            }
        }
        catch (Exception)
        {
            // Reporting is independent of application error handling.
        }
    }

    private void Sample(Process process, bool runtimeEnabled)
    {
        RefreshConsent();
        if (_installationId is null) return;

        var now = DateTimeOffset.UtcNow;
        var report = CurrentReport(now);
        process.Refresh();
        var cpu = process.TotalProcessorTime;
        var sample = Stopwatch.GetTimestamp();
        var elapsed = _lastSample == 0 ? 0 : Stopwatch.GetElapsedTime(_lastSample, sample).TotalSeconds;
        var elapsedSeconds = elapsed > 0 ? (int)Math.Round(Math.Min(elapsed, 5)) : 0;
        var cpuDelta = (cpu - _lastCpu).TotalSeconds;
        _lastSample = sample;
        _lastCpu = cpu;

        var duration = Math.Min(elapsedSeconds, 3600 - report.AppSeconds);
        if (duration == 0) return;
        var ram = process.WorkingSet64 / 1048576.0;
        var percent = Math.Clamp(100 * cpuDelta / (elapsed * Environment.ProcessorCount), 0, 100);
        report.RamMiB = Average(report.RamMiB, ram, report.AppSeconds, duration);
        report.CpuPercent = Average(report.CpuPercent, percent, report.AppSeconds, duration);
        report.AppSeconds += duration;
        RecordWidgets(report, duration, now.ToUnixTimeSeconds(), runtimeEnabled);
        AtomicJson.Write(DraftPath, report, JsonOptions);
    }

    private static void RecordWidgets(Report report, int duration, long end, bool runtimeEnabled)
    {
        try
        {
            var config = WidgetConfiguration.LoadOrCreate(ConfigPath);
            var rotation = config.Layout.Mode == "rotation" && config.Rotation.WidgetIds.Count != 0;
            foreach (var id in config.Widgets.Where(widget => widget.Enabled).Select(widget => widget.WidgetId)
                .Where(id => WidgetIdPattern().IsMatch(id)).Distinct())
            {
                var item = report.Widgets.Find(item => item.WidgetId == id);
                if (item is null)
                {
                    if (report.Widgets.Count >= 200) break;
                    item = new WidgetEntry { WidgetId = id };
                    report.Widgets.Add(item);
                }
                item.EnabledSeconds += duration;
                if (!runtimeEnabled) continue;
                if (!rotation)
                {
                    item.ActiveSeconds += duration;
                    continue;
                }
                var queue = config.Rotation.WidgetIds;
                var interval = Math.Max(5, config.Rotation.IntervalSeconds);
                for (var second = end - duration; second < end; second++)
                {
                    if (string.Equals(queue[(int)((second / interval) % queue.Count)], id, StringComparison.OrdinalIgnoreCase))
                    {
                        item.ActiveSeconds++;
                    }
                }
            }
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException)
        {
            // A config file being replaced should not discard the process sample.
        }
    }

    private Report CurrentReport(DateTimeOffset now)
    {
        if (_report is { } current && (now - current.StartedAt >= ReportInterval || current.AppSeconds >= 3600 ||
            current.AppVersion != CommunityWidgetUpdateChecker.ApplicationVersion))
        {
            if (current.AppSeconds > 0 || current.Errors.Count > 0)
            {
                Directory.CreateDirectory(QueuePath);
                AtomicJson.Write(DraftPath, current, JsonOptions);
                File.Move(DraftPath, Path.Combine(QueuePath, $"{current.ReportId}.json"), overwrite: true);
            }
            _report = null;
        }
        return _report ??= new Report
        {
            ReportId = Guid.NewGuid().ToString("N"),
            InstallationId = _installationId!,
            AppVersion = CommunityWidgetUpdateChecker.ApplicationVersion,
            WindowsVersion = Environment.OSVersion.Version.ToString(),
            StartedAt = now,
        };
    }

    private void RefreshConsent()
    {
        var installationId = ReadInstallationId();
        if (_checkedConsent && _installationId == installationId) return;
        _installationId = installationId;
        _report = null;
        _lastSample = 0;
        _sendAfter = DateTimeOffset.MinValue;

        var draft = ReadReport(DraftPath);
        if (installationId is not null && draft?.InstallationId == installationId)
        {
            _report = draft;
        }
        else
        {
            File.Delete(DraftPath);
        }
        if (Directory.Exists(QueuePath))
        {
            foreach (var path in Directory.EnumerateFiles(QueuePath, "*.json"))
            {
                if (installationId is null || ReadReport(path)?.InstallationId != installationId) File.Delete(path);
            }
        }
        _checkedConsent = true;
    }

    private async Task SendPendingAsync(CancellationToken cancellationToken)
    {
        if (_installationId is null || DateTimeOffset.UtcNow < _sendAfter || !Directory.Exists(QueuePath)) return;
        var paths = new DirectoryInfo(QueuePath).EnumerateFiles("*.json").OrderByDescending(file => file.LastWriteTimeUtc).ToArray();
        _sendAfter = DateTimeOffset.UtcNow + RetryInterval;
        foreach (var expired in paths.Skip(72)) expired.Delete();
        foreach (var file in paths.Take(72).Reverse())
        {
            if (ReadInstallationId() != _installationId) return;
            var report = ReadReport(file.FullName);
            if (report?.InstallationId != _installationId)
            {
                file.Delete();
                continue;
            }
            using var request = new HttpRequestMessage(HttpMethod.Post, Endpoint)
            {
                Content = JsonContent.Create(new
                {
                    report.SchemaVersion, report.ReportId, report.InstallationId, report.WindowsVersion,
                    report.AppSeconds, report.RamMiB, report.CpuPercent, report.Widgets, report.Errors,
                }, options: JsonOptions),
            };
            request.Headers.Add(CommunityWidgetUpdateChecker.VersionHeader, report.AppVersion);
            using var response = await Client.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, cancellationToken);
            if (!response.IsSuccessStatusCode && response.StatusCode is not (HttpStatusCode.BadRequest or HttpStatusCode.RequestEntityTooLarge)) return;
            file.Delete();
        }
        _sendAfter = DateTimeOffset.MinValue;
    }

    private static Report? ReadReport(string path)
    {
        try { return JsonSerializer.Deserialize<Report>(File.ReadAllText(path), JsonOptions); }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException) { return null; }
    }

    private static string? ReadInstallationId()
    {
        try
        {
            var consent = JsonSerializer.Deserialize<Consent>(File.ReadAllText(ChoicePath), JsonOptions);
            return consent is { Enabled: true, InstallationId: { } id } && InstallationIdPattern().IsMatch(id) ? id : null;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException) { return null; }
    }

    private static double Average(double? previous, double current, int seconds, int added) =>
        ((previous ?? 0) * seconds + current * added) / (seconds + added);

    private static string SafeCodeName(string? value, int length) =>
        new((value ?? "").Where(character => char.IsAsciiLetterOrDigit(character) || ".+`<>-_".Contains(character)).Take(length).ToArray());

    [GeneratedRegex("^[a-z0-9][a-z0-9._-]{0,127}$", RegexOptions.CultureInvariant)]
    private static partial Regex WidgetIdPattern();

    [GeneratedRegex("^[a-f0-9]{32}$", RegexOptions.CultureInvariant)]
    private static partial Regex InstallationIdPattern();

    private sealed record Consent(bool Enabled, string? InstallationId);

    private sealed class Report
    {
        public int SchemaVersion { get; set; } = 1;
        public string ReportId { get; set; } = "";
        public string InstallationId { get; set; } = "";
        public string AppVersion { get; set; } = "";
        public string WindowsVersion { get; set; } = "";
        public DateTimeOffset StartedAt { get; set; }
        public int AppSeconds { get; set; }
        public double? RamMiB { get; set; }
        public double? CpuPercent { get; set; }
        public List<WidgetEntry> Widgets { get; set; } = [];
        public List<ErrorEntry> Errors { get; set; } = [];
    }

    private sealed class WidgetEntry
    {
        public string WidgetId { get; set; } = "";
        public int EnabledSeconds { get; set; }
        public int ActiveSeconds { get; set; }
    }

    private sealed class ErrorEntry
    {
        public string Component { get; set; } = "";
        public string Kind { get; set; } = "";
        public string CallSite { get; set; } = "";
        public int Count { get; set; }
    }
}
