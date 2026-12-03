using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace TaskbarWidgets.Loader.Core;

internal sealed record AppGroupItem(
    string ItemId,
    string Label,
    string Target,
    string AppId = "");

internal sealed record AppGroupDefinition(string GroupName, IReadOnlyList<AppGroupItem> Items);

internal sealed record TaskbarAppGroupItem(string AppId, string Label);

internal static class AppGroupConfiguration
{
    internal const string WidgetId = "app-group";
    internal const string LaunchAction = "launchAppGroupItem";
    internal const string AddTaskbarItemAction = "addTaskbarAppGroupItem";
    internal const string RemoveTaskbarItemAction = "removeTaskbarAppGroupItem";
    internal const int MaximumItems = 12;
    private const int MaximumGroupNameLength = 64;
    private const int MaximumLabelLength = 80;
    private const int MaximumTargetLength = 2048;
    private const int ItemIdHashBytes = 12;
    private const string DefaultGroupName = "Apps";

    internal static AppGroupDefinition Parse(JsonObject? settings)
    {
        var groupName = NormalizeGroupName(ReadString(settings, "groupName"));
        var items = new List<AppGroupItem>(MaximumItems);
        var itemIds = new HashSet<string>(StringComparer.Ordinal);
        var itemsText = ReadString(settings, "items");
        foreach (var entry in (itemsText ?? "").Split(
                     ['\r', '\n', ';'],
                     StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
        {
            if (items.Count >= MaximumItems)
            {
                break;
            }

            var separator = entry.IndexOf('|');
            if (separator <= 0 || separator != entry.LastIndexOf('|'))
            {
                continue;
            }

            var label = entry[..separator].Trim();
            var target = NormalizeConfiguredTarget(entry[(separator + 1)..]);
            if (!IsValidLabel(label) || !IsSupportedTarget(target))
            {
                continue;
            }

            var itemId = CreateStableItemId(target);
            if (!itemIds.Add(itemId))
            {
                continue;
            }

            items.Add(new AppGroupItem(itemId, label, target));
        }

        if (settings?["taskbarApps"] is JsonArray taskbarApps)
        {
            foreach (var node in taskbarApps)
            {
                if (items.Count >= MaximumItems)
                {
                    break;
                }
                if (node is not JsonObject app ||
                    !TryNormalizeTaskbarApp(
                        ReadString(app, "appId"),
                        ReadString(app, "label"),
                        out var taskbarItem))
                {
                    continue;
                }

                var itemId = CreateStableAppIdItemId(taskbarItem.AppId);
                if (itemIds.Add(itemId))
                {
                    items.Add(new AppGroupItem(
                        itemId,
                        taskbarItem.Label,
                        "",
                        taskbarItem.AppId));
                }
            }
        }

        return new AppGroupDefinition(groupName, items);
    }

    internal static string CreateStableItemId(string target)
    {
        var canonical = NormalizeConfiguredTarget(target)
            .Replace('/', '\\')
            .ToUpperInvariant();
        var hash = SHA256.HashData(Encoding.UTF8.GetBytes(canonical));
        return $"app-{Convert.ToHexString(hash.AsSpan(0, ItemIdHashBytes)).ToLowerInvariant()}";
    }

    internal static string CreateStableAppIdItemId(string appId)
    {
        var canonical = $"APPID\0{NormalizeAppId(appId).ToUpperInvariant()}";
        var hash = SHA256.HashData(Encoding.UTF8.GetBytes(canonical));
        return $"app-{Convert.ToHexString(hash.AsSpan(0, ItemIdHashBytes)).ToLowerInvariant()}";
    }

    internal static bool IsValidItemId(string? itemId)
    {
        if (itemId is null || itemId.Length != 4 + ItemIdHashBytes * 2 ||
            !itemId.StartsWith("app-", StringComparison.Ordinal))
        {
            return false;
        }

        return itemId.AsSpan(4).IndexOfAnyExcept("0123456789abcdef") < 0;
    }

    internal static bool TryReadLaunchItemId(JsonElement? arguments, out string itemId)
    {
        itemId = "";
        if (arguments is not { ValueKind: JsonValueKind.Object } value)
        {
            return false;
        }

        var propertyCount = 0;
        foreach (var property in value.EnumerateObject())
        {
            propertyCount++;
            if (!string.Equals(property.Name, "itemId", StringComparison.Ordinal) ||
                property.Value.ValueKind != JsonValueKind.String)
            {
                return false;
            }

            itemId = property.Value.GetString() ?? "";
        }

        return propertyCount == 1 && IsValidItemId(itemId);
    }

    internal static bool TryReadAddTaskbarItem(
        JsonElement? arguments,
        out TaskbarAppGroupItem item)
    {
        item = new TaskbarAppGroupItem("", "");
        if (arguments is not { ValueKind: JsonValueKind.Object } value)
        {
            return false;
        }

        string? label = null;
        string? appId = null;
        var propertyCount = 0;
        foreach (var property in value.EnumerateObject())
        {
            propertyCount++;
            if (string.Equals(property.Name, "label", StringComparison.Ordinal) &&
                property.Value.ValueKind == JsonValueKind.String && label is null)
            {
                label = property.Value.GetString();
            }
            else if (string.Equals(property.Name, "appId", StringComparison.Ordinal) &&
                     property.Value.ValueKind == JsonValueKind.String && appId is null)
            {
                appId = property.Value.GetString();
            }
            else
            {
                return false;
            }
        }

        return propertyCount == 2 &&
               TryNormalizeTaskbarApp(appId, label, out item);
    }

    internal static bool TryReadRemoveItemId(JsonElement? arguments, out string itemId) =>
        TryReadLaunchItemId(arguments, out itemId);

    internal static string SerializeItems(IEnumerable<AppGroupItem> items) =>
        string.Join('\n', items
            .Where(item => string.IsNullOrEmpty(item.AppId))
            .Take(MaximumItems)
            .Select(item => $"{item.Label}|{item.Target}"));

    internal static JsonArray SerializeTaskbarApps(IEnumerable<AppGroupItem> items)
    {
        var result = new JsonArray();
        foreach (var item in items.Where(item => !string.IsNullOrEmpty(item.AppId))
                     .Take(MaximumItems))
        {
            result.Add(new JsonObject
            {
                ["appId"] = item.AppId,
                ["label"] = item.Label
            });
        }
        return result;
    }

    internal static bool TryNormalizeTaskbarApp(
        string? appId,
        string? label,
        out TaskbarAppGroupItem item)
    {
        var normalizedAppId = NormalizeAppId(appId);
        var normalizedLabel = label?.Trim() ?? "";
        item = new TaskbarAppGroupItem(normalizedAppId, normalizedLabel);
        return IsSupportedAppId(normalizedAppId) && IsValidLabel(normalizedLabel);
    }

    private static string NormalizeGroupName(string? value)
    {
        var groupName = value?.Trim() ?? "";
        return groupName.Length is > 0 and <= MaximumGroupNameLength &&
               !ContainsControlCharacter(groupName)
            ? groupName
            : DefaultGroupName;
    }

    private static bool IsValidLabel(string value) =>
        value.Length is > 0 and <= MaximumLabelLength &&
        !ContainsControlCharacter(value);

    private static bool IsSupportedTarget(string value) =>
        value.Length is > 0 and <= MaximumTargetLength &&
        !ContainsControlCharacter(value) &&
        (value.EndsWith(".lnk", StringComparison.OrdinalIgnoreCase) ||
         value.EndsWith(".exe", StringComparison.OrdinalIgnoreCase));

    private static bool ContainsControlCharacter(string value) =>
        value.Any(char.IsControl);

    private static bool IsSupportedAppId(string value) =>
        value.Length is > 0 and <= 256 &&
        !ContainsControlCharacter(value) &&
        value.IndexOfAny([';', '|', '"']) < 0;

    private static string NormalizeAppId(string? value)
    {
        var appId = value?.Trim() ?? "";
        const string automationPrefix = "Appid:";
        if (appId.StartsWith(automationPrefix, StringComparison.OrdinalIgnoreCase))
        {
            appId = appId[automationPrefix.Length..].Trim();
        }
        return appId;
    }

    private static string NormalizeConfiguredTarget(string? value)
    {
        var target = value?.Trim() ?? "";
        if (target.Length >= 2 && target[0] == '"' && target[^1] == '"')
        {
            target = target[1..^1].Trim();
        }
        return target;
    }

    private static string? ReadString(JsonObject? settings, string key)
    {
        if (settings is null || !settings.TryGetPropertyValue(key, out var node) || node is null)
        {
            return null;
        }

        try
        {
            return node.GetValue<string>();
        }
        catch (InvalidOperationException)
        {
            return null;
        }
    }
}

internal static class AppGroupMembershipCommandHandler
{
    private static readonly object SyncRoot = new();

    internal static bool TryAdd(
        string configPath,
        string? instanceId,
        TaskbarAppGroupItem droppedItem)
    {
        if (!CanMutate(configPath, instanceId) ||
            !AppGroupConfiguration.TryNormalizeTaskbarApp(
                droppedItem.AppId, droppedItem.Label, out var normalizedItem))
        {
            return false;
        }

        lock (SyncRoot)
        {
            try
            {
                var configuration = WidgetConfiguration.LoadOrCreate(configPath);
                var instance = FindGroup(configuration, instanceId!);
                if (instance is null)
                {
                    return false;
                }

                var definition = AppGroupConfiguration.Parse(instance.Settings);
                if (definition.Items.Any(existing =>
                        string.Equals(existing.AppId, normalizedItem.AppId,
                            StringComparison.OrdinalIgnoreCase)))
                {
                    return true;
                }
                if (definition.Items.Count >= AppGroupConfiguration.MaximumItems)
                {
                    return false;
                }

                var items = definition.Items.ToList();
                items.Add(new AppGroupItem(
                    AppGroupConfiguration.CreateStableAppIdItemId(normalizedItem.AppId),
                    normalizedItem.Label,
                    "",
                    normalizedItem.AppId));
                PersistItems(instance, items);
                configuration.Save(configPath);
                return true;
            }
            catch
            {
                return false;
            }
        }
    }

    internal static bool TryRemove(
        string configPath,
        string? instanceId,
        string? itemId)
    {
        if (!CanMutate(configPath, instanceId) ||
            !AppGroupConfiguration.IsValidItemId(itemId))
        {
            return false;
        }

        lock (SyncRoot)
        {
            try
            {
                var configuration = WidgetConfiguration.LoadOrCreate(configPath);
                var instance = FindGroup(configuration, instanceId!);
                if (instance is null)
                {
                    return false;
                }

                var definition = AppGroupConfiguration.Parse(instance.Settings);
                var items = definition.Items
                    .Where(item => !string.Equals(item.ItemId, itemId, StringComparison.Ordinal))
                    .ToList();
                if (items.Count == definition.Items.Count)
                {
                    return false;
                }

                PersistItems(instance, items);
                configuration.Save(configPath);
                return true;
            }
            catch
            {
                return false;
            }
        }
    }

    private static bool CanMutate(string configPath, string? instanceId) =>
        File.Exists(configPath) && WidgetConfiguration.IsSafeInstanceId(instanceId);

    private static WidgetInstanceConfiguration? FindGroup(
        WidgetConfiguration configuration,
        string instanceId) =>
        configuration.Widgets.FirstOrDefault(widget =>
            widget.Enabled &&
            string.Equals(widget.InstanceId, instanceId, StringComparison.OrdinalIgnoreCase) &&
            string.Equals(widget.WidgetId, AppGroupConfiguration.WidgetId,
                StringComparison.OrdinalIgnoreCase));

    private static void PersistItems(
        WidgetInstanceConfiguration instance,
        IEnumerable<AppGroupItem> items)
    {
        instance.Settings["items"] = AppGroupConfiguration.SerializeItems(items);
        instance.Settings["taskbarApps"] = AppGroupConfiguration.SerializeTaskbarApps(items);
    }
}

internal static class AppGroupCommandHandler
{
    private const int MaximumResolvedPathLength = 32767;

    internal static bool TryLaunch(
        string configPath,
        string? instanceId,
        string? itemId)
    {
        if (!WidgetConfiguration.IsSafeInstanceId(instanceId) ||
            !AppGroupConfiguration.IsValidItemId(itemId) ||
            !File.Exists(configPath))
        {
            return false;
        }

        try
        {
            var configuration = WidgetConfiguration.LoadOrCreate(configPath);
            var instance = configuration.Widgets.FirstOrDefault(widget =>
                widget.Enabled &&
                string.Equals(widget.InstanceId, instanceId, StringComparison.OrdinalIgnoreCase) &&
                string.Equals(widget.WidgetId, AppGroupConfiguration.WidgetId,
                    StringComparison.OrdinalIgnoreCase));
            if (instance is null)
            {
                return false;
            }

            var item = AppGroupConfiguration.Parse(instance.Settings).Items.FirstOrDefault(candidate =>
                string.Equals(candidate.ItemId, itemId, StringComparison.Ordinal));
            if (item is null)
            {
                return false;
            }

            if (!string.IsNullOrEmpty(item.AppId))
            {
                if (!AppGroupConfiguration.TryNormalizeTaskbarApp(
                        item.AppId, item.Label, out var taskbarItem))
                {
                    return false;
                }
                if (AppGroupLaunchResolver.TryResolveTaskbarAppLaunchTarget(
                        taskbarItem.AppId, out var launchTarget))
                {
                    _ = Process.Start(new ProcessStartInfo
                    {
                        FileName = launchTarget,
                        WorkingDirectory = Path.GetDirectoryName(launchTarget) ??
                            AppPaths.InstallDirectory,
                        UseShellExecute = true
                    });
                    return true;
                }
                _ = Process.Start(new ProcessStartInfo
                {
                    FileName = $"shell:AppsFolder\\{taskbarItem.AppId}",
                    UseShellExecute = true
                });
                return true;
            }
            if (!TryResolveTarget(item.Target, out var target))
            {
                return false;
            }

            _ = Process.Start(new ProcessStartInfo
            {
                FileName = target,
                WorkingDirectory = Path.GetDirectoryName(target) ?? AppPaths.InstallDirectory,
                UseShellExecute = true
            });
            return true;
        }
        catch
        {
            return false;
        }
    }

    internal static bool TryResolveTarget(string configuredTarget, out string resolvedTarget)
    {
        resolvedTarget = "";
        if (string.IsNullOrWhiteSpace(configuredTarget) || configuredTarget.Any(char.IsControl))
        {
            return false;
        }

        string expanded;
        try
        {
            expanded = Environment.ExpandEnvironmentVariables(configuredTarget).Trim();
        }
        catch
        {
            return false;
        }

        if (expanded.Length is 0 or > MaximumResolvedPathLength || expanded.Any(char.IsControl))
        {
            return false;
        }

        var extension = Path.GetExtension(expanded);
        if (string.Equals(extension, ".exe", StringComparison.OrdinalIgnoreCase) &&
            string.Equals(Path.GetFileName(expanded), expanded, StringComparison.Ordinal))
        {
            return TrySearchExecutable(expanded, out resolvedTarget);
        }

        if (!string.Equals(extension, ".exe", StringComparison.OrdinalIgnoreCase) &&
            !string.Equals(extension, ".lnk", StringComparison.OrdinalIgnoreCase))
        {
            return false;
        }

        try
        {
            if (!Path.IsPathFullyQualified(expanded))
            {
                return false;
            }

            var fullPath = Path.GetFullPath(expanded);
            if (!File.Exists(fullPath))
            {
                return false;
            }

            resolvedTarget = fullPath;
            return true;
        }
        catch
        {
            return false;
        }
    }

    private static bool TrySearchExecutable(string fileName, out string resolvedTarget)
    {
        resolvedTarget = "";
        var buffer = new StringBuilder(MaximumResolvedPathLength);
        var executableSearchPath = string.Join(
            Path.PathSeparator,
            new[]
            {
                Environment.SystemDirectory,
                Environment.GetEnvironmentVariable("PATH") ?? ""
            }.Where(value => !string.IsNullOrWhiteSpace(value)));
        var length = SearchPath(
            executableSearchPath,
            fileName,
            null,
            buffer.Capacity,
            buffer,
            out _);
        if (length == 0 || length >= buffer.Capacity)
        {
            return false;
        }

        var path = buffer.ToString();
        if (!path.EndsWith(".exe", StringComparison.OrdinalIgnoreCase) || !File.Exists(path))
        {
            return false;
        }

        resolvedTarget = path;
        return true;
    }

    [DllImport("kernel32.dll", EntryPoint = "SearchPathW", CharSet = CharSet.Unicode,
        SetLastError = true, ExactSpelling = true)]
    private static extern uint SearchPath(
        string? path,
        string fileName,
        string? extension,
        int bufferLength,
        StringBuilder buffer,
        out IntPtr filePart);
}
