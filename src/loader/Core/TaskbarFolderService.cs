using System.Diagnostics;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace TaskbarWidgets.Loader.Core;

internal sealed class TaskbarFoldersDocument
{
    public int SchemaVersion { get; set; } = 1;
    public bool Enabled { get; set; }
    public long Revision { get; set; }
    public List<TaskbarFolderDefinition> Folders { get; set; } = [];
}

internal sealed class TaskbarFolderDefinition
{
    public string Id { get; set; } = "";
    public string Name { get; set; } = "Apps";
    public string AnchorAppKey { get; set; } = "";
    public List<TaskbarFolderMember> Members { get; set; } = [];
}

internal sealed class TaskbarFolderMember
{
    public string AppKey { get; set; } = "";
    public string AppId { get; set; } = "";
    public string Label { get; set; } = "";
}

internal sealed record TaskbarFolderSnapshotMember(
    string AppKey,
    string AppId,
    string Label,
    string IconPath);

internal sealed record TaskbarFolderSnapshotFolder(
    string Id,
    string Name,
    string AnchorAppKey,
    IReadOnlyList<TaskbarFolderSnapshotMember> Members);

internal sealed record TaskbarFoldersSnapshot(
    bool Enabled,
    long Revision,
    IReadOnlyList<TaskbarFolderSnapshotFolder> Folders);

internal static class TaskbarFolderService
{
    internal const string StateId = "taskbar-folders";
    internal const int MaximumMembers = 8;

    private static readonly object SyncRoot = new();
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        WriteIndented = true
    };
    private static readonly string StoreDirectory = Path.Combine(
        AppPaths.DataDirectory, "TaskbarFolders");
    private static readonly string StorePath = Path.Combine(
        StoreDirectory, "folders.json");
    private static readonly string LegacyConfigPath = Path.Combine(
        AppPaths.DataDirectory, "config.json");
    private static readonly string IconCacheDirectory = Path.Combine(
        AppPaths.DataDirectory, "Cache", "TaskbarFolderIcons");
    internal static void Initialize()
    {
        try
        {
            Directory.CreateDirectory(StoreDirectory);
            EnsureStoreExists();
            DisableLegacyWidget();
            PublishSnapshot(Load());
        }
        catch (Exception ex)
        {
            new WidgetStateStore().Write(
                StateId,
                new TaskbarFoldersSnapshot(false, 0, []),
                "error",
                $"Taskbar folders are unavailable: {ex.Message}");
        }
    }

    internal static bool TryGroup(TaskbarFolderGroupArgument argument)
    {
        if (!TryNormalizeMember(argument.Source, out var source) ||
            !TryNormalizeMember(argument.Destination, out var destination) ||
            string.Equals(source.AppKey, destination.AppKey, StringComparison.Ordinal))
        {
            return false;
        }

        lock (SyncRoot)
        {
            var document = Load();
            if (!document.Enabled)
            {
                return false;
            }

            RemoveMemberFromOtherFolders(document, source.AppKey, exceptFolderId: null);
            var folder = document.Folders.FirstOrDefault(candidate =>
                candidate.Members.Any(member =>
                    string.Equals(member.AppKey, destination.AppKey, StringComparison.Ordinal)));
            if (folder is null)
            {
                RemoveMemberFromOtherFolders(document, destination.AppKey, exceptFolderId: null);
                folder = new TaskbarFolderDefinition
                {
                    Id = CreateFolderId(destination.AppId),
                    Name = "Apps",
                    AnchorAppKey = destination.AppKey,
                    Members = [destination]
                };
                document.Folders.Add(folder);
            }

            if (folder.Members.Count >= MaximumMembers)
            {
                return false;
            }
            if (folder.Members.All(member =>
                    !string.Equals(member.AppKey, source.AppKey, StringComparison.Ordinal)))
            {
                folder.Members.Add(source);
            }
            Normalize(document);
            Save(document);
            return true;
        }
    }

    internal static bool TryRemove(string? folderId, string? appKey)
    {
        if (!TaskbarFolderCommandContract.IsSafeKey(folderId, 80) ||
            !TaskbarFolderCommandContract.IsSafeKey(appKey, 80))
        {
            return false;
        }
        lock (SyncRoot)
        {
            var document = Load();
            var folder = document.Folders.FirstOrDefault(candidate =>
                string.Equals(candidate.Id, folderId, StringComparison.Ordinal));
            if (folder is null)
            {
                return false;
            }
            var removed = folder.Members.RemoveAll(member =>
                string.Equals(member.AppKey, appKey, StringComparison.Ordinal)) > 0;
            if (!removed)
            {
                return false;
            }
            Normalize(document);
            Save(document);
            return true;
        }
    }

    internal static bool TrySetEnabled(bool enabled)
    {
        lock (SyncRoot)
        {
            var document = Load();
            if (document.Enabled == enabled)
            {
                PublishSnapshot(document);
                return true;
            }
            document.Enabled = enabled;
            Save(document);
            return true;
        }
    }

    internal static bool TryClear()
    {
        lock (SyncRoot)
        {
            var document = Load();
            document.Folders.Clear();
            Save(document);
            return true;
        }
    }

    internal static bool TryLaunch(string? folderId, string? appKey)
    {
        if (!TaskbarFolderCommandContract.IsSafeKey(folderId, 80) ||
            !TaskbarFolderCommandContract.IsSafeKey(appKey, 80))
        {
            return false;
        }
        try
        {
            var document = Load();
            if (!document.Enabled)
            {
                return false;
            }
            var member = document.Folders
                .FirstOrDefault(folder => string.Equals(folder.Id, folderId, StringComparison.Ordinal))?
                .Members.FirstOrDefault(candidate =>
                    string.Equals(candidate.AppKey, appKey, StringComparison.Ordinal));
            if (member is null)
            {
                return false;
            }
            if (AppGroupLaunchResolver.TryResolveTaskbarAppLaunchTarget(member.AppId, out var target))
            {
                _ = Process.Start(new ProcessStartInfo
                {
                    FileName = target,
                    WorkingDirectory = Path.GetDirectoryName(target) ?? AppPaths.InstallDirectory,
                    UseShellExecute = true
                });
                return true;
            }
            _ = Process.Start(new ProcessStartInfo
            {
                FileName = $"shell:AppsFolder\\{member.AppId}",
                UseShellExecute = true
            });
            return true;
        }
        catch
        {
            return false;
        }
    }

    internal static TaskbarFoldersSnapshot BuildSnapshot()
    {
        return BuildSnapshot(Load());
    }

    private static TaskbarFoldersSnapshot BuildSnapshot(
        TaskbarFoldersDocument document)
    {
        if (!document.Enabled)
        {
            return new TaskbarFoldersSnapshot(false, document.Revision, []);
        }

        var folders = document.Folders.Select(folder =>
            new TaskbarFolderSnapshotFolder(
                folder.Id,
                folder.Name,
                folder.AnchorAppKey,
                folder.Members.Select(member =>
                {
                    var item = new AppGroupItem(member.AppKey, member.Label, "", member.AppId);
                    var iconPath = AppGroupIconCache.TryGetOrCreate(
                        IconCacheDirectory, item, out var cachedPath)
                        ? cachedPath
                        : "";
                    return new TaskbarFolderSnapshotMember(
                        member.AppKey, member.AppId, member.Label, iconPath);
                }).ToList())).ToList();
        return new TaskbarFoldersSnapshot(document.Enabled, document.Revision, folders);
    }

    private static bool TryNormalizeMember(
        TaskbarFolderAppArgument input, out TaskbarFolderMember member)
    {
        member = new();
        if (!AppGroupConfiguration.TryNormalizeTaskbarApp(input.AppId, input.Label, out var item))
        {
            return false;
        }
        member = new TaskbarFolderMember
        {
            AppKey = AppGroupConfiguration.CreateStableAppIdItemId(item.AppId),
            AppId = item.AppId,
            Label = item.Label
        };
        return true;
    }

    private static void EnsureStoreExists()
    {
        lock (SyncRoot)
        {
            if (File.Exists(StorePath))
            {
                return;
            }
            Save(ImportLegacy());
        }
    }

    private static TaskbarFoldersDocument ImportLegacy()
    {
        var document = new TaskbarFoldersDocument();
        try
        {
            if (!File.Exists(LegacyConfigPath))
            {
                return document;
            }
            var configuration = WidgetConfiguration.LoadOrCreate(LegacyConfigPath);
            var legacy = configuration.Widgets.FirstOrDefault(widget =>
                string.Equals(widget.WidgetId, AppGroupConfiguration.WidgetId,
                    StringComparison.OrdinalIgnoreCase));
            if (legacy is null)
            {
                return document;
            }
            var parsed = AppGroupConfiguration.Parse(legacy.Settings);
            var members = parsed.Items
                .Where(item => !string.IsNullOrWhiteSpace(item.AppId))
                .Select(item => new TaskbarFolderMember
                {
                    AppKey = AppGroupConfiguration.CreateStableAppIdItemId(item.AppId),
                    AppId = item.AppId,
                    Label = item.Label
                })
                .DistinctBy(item => item.AppKey, StringComparer.Ordinal)
                .Take(MaximumMembers)
                .ToList();
            if (members.Count >= 2)
            {
                document.Enabled = legacy.Enabled;
                document.Folders.Add(new TaskbarFolderDefinition
                {
                    Id = CreateFolderId(members[0].AppId),
                    Name = parsed.GroupName,
                    AnchorAppKey = members[0].AppKey,
                    Members = members
                });
            }
        }
        catch
        {
            // Migration is best-effort. An empty, disabled store is fail-open.
        }
        return document;
    }

    private static void DisableLegacyWidget()
    {
        try
        {
            if (!File.Exists(LegacyConfigPath))
            {
                return;
            }
            var configuration = WidgetConfiguration.LoadOrCreate(LegacyConfigPath);
            var changed = false;
            foreach (var widget in configuration.Widgets.Where(widget =>
                         string.Equals(widget.WidgetId, AppGroupConfiguration.WidgetId,
                             StringComparison.OrdinalIgnoreCase)))
            {
                if (widget.Enabled)
                {
                    widget.Enabled = false;
                    changed = true;
                }
            }
            if (changed)
            {
                configuration.Save(LegacyConfigPath);
            }
        }
        catch
        {
            // The independent feature remains fail-open if legacy cleanup fails.
        }
    }

    private static TaskbarFoldersDocument Load()
    {
        EnsureStoreExists();
        var document = JsonSerializer.Deserialize<TaskbarFoldersDocument>(
            File.ReadAllText(StorePath), JsonOptions) ?? new TaskbarFoldersDocument();
        Normalize(document);
        return document;
    }

    private static void Save(TaskbarFoldersDocument document)
    {
        Normalize(document);
        document.Revision = Math.Max(document.Revision + 1, DateTimeOffset.UtcNow.ToUnixTimeMilliseconds());
        AtomicJson.Write(StorePath, document, JsonOptions);
        PublishSnapshot(document);
    }

    private static void PublishSnapshot(TaskbarFoldersDocument document) =>
        new WidgetStateStore().Write(StateId, BuildSnapshot(document));

    private static void Normalize(TaskbarFoldersDocument document)
    {
        document.SchemaVersion = 1;
        var globallyAssigned = new HashSet<string>(StringComparer.Ordinal);
        var folderIds = new HashSet<string>(StringComparer.Ordinal);
        foreach (var folder in document.Folders)
        {
            folder.Name = NormalizeLabel(folder.Name, "Apps", 64);
            folder.Members = folder.Members
                .Where(member => IsSafeKey(member.AppKey, 80) &&
                                 !string.IsNullOrWhiteSpace(member.AppId) &&
                                 globallyAssigned.Add(member.AppKey))
                .Take(MaximumMembers)
                .ToList();
            foreach (var member in folder.Members)
            {
                member.Label = NormalizeLabel(member.Label, member.AppId, 80);
            }
            if (folder.Members.All(member =>
                    !string.Equals(member.AppKey, folder.AnchorAppKey, StringComparison.Ordinal)))
            {
                folder.AnchorAppKey = folder.Members.FirstOrDefault()?.AppKey ?? "";
            }
            if (!IsSafeKey(folder.Id, 80) || !folderIds.Add(folder.Id))
            {
                folder.Id = CreateFolderId(folder.AnchorAppKey);
                folderIds.Add(folder.Id);
            }
        }
        document.Folders.RemoveAll(folder => folder.Members.Count < 2);
    }

    private static void RemoveMemberFromOtherFolders(
        TaskbarFoldersDocument document, string appKey, string? exceptFolderId)
    {
        foreach (var folder in document.Folders)
        {
            if (string.Equals(folder.Id, exceptFolderId, StringComparison.Ordinal))
            {
                continue;
            }
            folder.Members.RemoveAll(member =>
                string.Equals(member.AppKey, appKey, StringComparison.Ordinal));
        }
        document.Folders.RemoveAll(folder => folder.Members.Count < 2);
    }

    private static string CreateFolderId(string seed)
    {
        var nonce = $"{seed}\0{Guid.NewGuid():N}";
        var hash = SHA256.HashData(Encoding.UTF8.GetBytes(nonce));
        return $"folder-{Convert.ToHexString(hash.AsSpan(0, 10)).ToLowerInvariant()}";
    }

    private static string NormalizeLabel(string? value, string fallback, int maximum)
    {
        var normalized = new string((value ?? "").Trim().Where(character => !char.IsControl(character)).ToArray());
        if (normalized.Length == 0)
        {
            normalized = fallback;
        }
        return normalized.Length <= maximum ? normalized : normalized[..maximum];
    }

    private static bool IsSafeKey(string? value, int maximum) =>
        !string.IsNullOrWhiteSpace(value) && value.Length <= maximum &&
        value.All(character => char.IsAsciiLetterOrDigit(character) || character is '-' or '_');

}
