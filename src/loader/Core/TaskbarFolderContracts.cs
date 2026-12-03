using System.Text.Json;

namespace TaskbarWidgets.Loader.Core;

internal sealed record TaskbarFolderAppArgument(string AppId, string Label);

internal sealed record TaskbarFolderGroupArgument(
    TaskbarFolderAppArgument Source,
    TaskbarFolderAppArgument Destination);

internal static class TaskbarFolderCommandContract
{
    internal const string GroupAction = "taskbarFolderGroup";
    internal const string RemoveAction = "taskbarFolderRemove";
    internal const string LaunchAction = "taskbarFolderLaunch";
    internal const string SetEnabledAction = "taskbarFoldersSetEnabled";
    internal const string ClearAction = "taskbarFoldersClear";

    internal static bool TryReadGroupArgument(
        JsonElement? arguments, out TaskbarFolderGroupArgument value)
    {
        value = new(new("", ""), new("", ""));
        if (arguments is not { ValueKind: JsonValueKind.Object } root ||
            !TryReadApp(root, "source", out var source) ||
            !TryReadApp(root, "destination", out var destination) ||
            root.EnumerateObject().Count() != 2)
        {
            return false;
        }
        value = new(source, destination);
        return IsValidApp(source) && IsValidApp(destination);
    }

    internal static bool TryReadMemberArgument(
        JsonElement? arguments, out string folderId, out string appKey)
    {
        folderId = "";
        appKey = "";
        if (arguments is not { ValueKind: JsonValueKind.Object } root ||
            root.EnumerateObject().Count() != 2 ||
            !root.TryGetProperty("folderId", out var folder) ||
            folder.ValueKind != JsonValueKind.String ||
            !root.TryGetProperty("appKey", out var app) ||
            app.ValueKind != JsonValueKind.String)
        {
            return false;
        }
        folderId = folder.GetString() ?? "";
        appKey = app.GetString() ?? "";
        return IsSafeKey(folderId, 80) && IsSafeKey(appKey, 80);
    }

    internal static bool TryReadEnabled(JsonElement? arguments, out bool enabled)
    {
        enabled = false;
        if (arguments is not { ValueKind: JsonValueKind.Object } root ||
            root.EnumerateObject().Count() != 1 ||
            !root.TryGetProperty("enabled", out var value) ||
            value.ValueKind is not (JsonValueKind.True or JsonValueKind.False))
        {
            return false;
        }
        enabled = value.GetBoolean();
        return true;
    }

    internal static bool IsValidApp(TaskbarFolderAppArgument input) =>
        AppGroupConfiguration.TryNormalizeTaskbarApp(
            input.AppId, input.Label, out _);

    internal static bool IsSafeKey(string? value, int maximum) =>
        !string.IsNullOrWhiteSpace(value) && value.Length <= maximum &&
        value.All(character =>
            char.IsAsciiLetterOrDigit(character) || character is '-' or '_');

    private static bool TryReadApp(
        JsonElement root, string name, out TaskbarFolderAppArgument value)
    {
        value = new("", "");
        if (!root.TryGetProperty(name, out var node) ||
            node.ValueKind != JsonValueKind.Object ||
            node.EnumerateObject().Count() != 2 ||
            !node.TryGetProperty("appId", out var appId) ||
            appId.ValueKind != JsonValueKind.String ||
            !node.TryGetProperty("label", out var label) ||
            label.ValueKind != JsonValueKind.String)
        {
            return false;
        }
        value = new(appId.GetString() ?? "", label.GetString() ?? "");
        return true;
    }
}
