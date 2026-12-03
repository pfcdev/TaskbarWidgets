using System.Runtime.InteropServices;
using System.Text.Json;
using TaskbarWidgets.Loader.Core;

namespace TaskbarWidgets.Loader;

internal static class DiskUsageWorker
{
    public const string Id = "system-disk-usage";
    private static readonly WidgetStateStore StateStore = new();
    private static readonly string ConfigPath = Path.Combine(AppPaths.DataDirectory, "config.json");

    public static async Task RunAsync(CancellationToken cancellationToken)
    {
        string? previousDrive = null;
        var refreshAt = DateTimeOffset.MinValue;
        using var timer = new PeriodicTimer(TimeSpan.FromSeconds(2));
        while (await timer.WaitForNextTickAsync(cancellationToken))
        {
            if (!ProviderActivation.IsEnabled(Id))
            {
                previousDrive = null;
                continue;
            }
            var drive = ReadConfiguredDrive();
            if (drive == previousDrive && DateTimeOffset.UtcNow < refreshAt) continue;

            var reading = await Task.Run(() => ReadUsage(drive), cancellationToken).WaitAsync(cancellationToken);
            StateStore.Write(Id, reading, reading.Loaded ? "ok" : "unavailable");
            previousDrive = drive;
            refreshAt = DateTimeOffset.UtcNow.AddSeconds(10);
        }
    }

    private static string ReadConfiguredDrive()
    {
        try
        {
            using var file = new FileStream(ConfigPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            var config = JsonSerializer.Deserialize<WidgetConfiguration>(file, WidgetConfiguration.JsonOptions());
            var widget = config?.Widgets.Find(widget => widget.Enabled && widget.WidgetId == Id);
            if (widget?.Settings["drive"] is System.Text.Json.Nodes.JsonValue value &&
                value.TryGetValue<string>(out var drive))
            {
                return drive;
            }
        }
        catch (IOException) { }
        catch (JsonException) { }
        return "system";
    }

    internal static DiskUsageReading ReadUsage(string drive)
    {
        if (drive == "system")
        {
            drive = Path.GetPathRoot(Environment.SystemDirectory)?.TrimEnd('\\') ?? "";
        }
        if (drive.Length != 2 || !char.IsAsciiLetter(drive[0]) || drive[1] != ':')
        {
            return new(false, "", 0, 0, 0);
        }
        drive = drive.ToUpperInvariant();
        if (!GetDiskFreeSpaceEx(drive + "\\", out var available, out var capacity, out _) || capacity == 0)
        {
            return new(false, drive, 0, 0, 0);
        }
        var free = Math.Min(capacity, available);
        var used = capacity - free;
        return new(true, drive, used, free, 100.0 * used / capacity);
    }

    [DllImport("kernel32.dll", EntryPoint = "GetDiskFreeSpaceExW", CharSet = CharSet.Unicode)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetDiskFreeSpaceEx(string path, out ulong available, out ulong total, out ulong totalFree);
}

internal sealed record DiskUsageReading(bool Loaded, string Drive, ulong UsedBytes, ulong FreeBytes, double UsedPercent);
