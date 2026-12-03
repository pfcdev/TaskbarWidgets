namespace TaskbarWidgets.Loader.Core;

internal static class AppGroupLaunchResolver
{
    internal static bool TryResolveTaskbarAppLaunchTarget(
        string appId,
        out string launchTarget)
    {
        launchTarget = "";
        if (string.IsNullOrWhiteSpace(appId) || appId.Any(char.IsControl))
        {
            return false;
        }

        var normalizedAppId = appId.Trim();
        var expandedAppId = Environment.ExpandEnvironmentVariables(normalizedAppId);
        if (Path.IsPathFullyQualified(expandedAppId) && File.Exists(expandedAppId))
        {
            launchTarget = Path.GetFullPath(expandedAppId);
            return true;
        }

        if (TryFindStartMenuShortcut(normalizedAppId, out var shortcutPath))
        {
            launchTarget = shortcutPath;
            return true;
        }

        return false;
    }

    internal static string NormalizeIdentityLeaf(string value)
    {
        var separator = value.LastIndexOfAny(['.', '!', '\\', '/']);
        var leaf = separator >= 0 ? value[(separator + 1)..] : value;
        return new string(leaf.Where(char.IsLetterOrDigit)
            .Select(char.ToUpperInvariant)
            .ToArray());
    }

    private static bool TryFindStartMenuShortcut(string appId, out string shortcutPath)
    {
        shortcutPath = "";
        var identityLeaf = NormalizeIdentityLeaf(appId);
        var roots = new[]
        {
            Environment.GetFolderPath(Environment.SpecialFolder.StartMenu),
            Environment.GetFolderPath(Environment.SpecialFolder.CommonStartMenu)
        };
        foreach (var root in roots.Distinct(StringComparer.OrdinalIgnoreCase))
        {
            if (string.IsNullOrWhiteSpace(root) || !Directory.Exists(root))
            {
                continue;
            }

            try
            {
                foreach (var candidate in Directory.EnumerateFiles(
                             root,
                             "*.lnk",
                             SearchOption.AllDirectories))
                {
                    var shortcutName = Path.GetFileNameWithoutExtension(candidate);
                    if (string.Equals(shortcutName, appId,
                            StringComparison.OrdinalIgnoreCase) ||
                        (identityLeaf.Length >= 5 &&
                         string.Equals(NormalizeIdentityLeaf(shortcutName),
                             identityLeaf, StringComparison.Ordinal)))
                    {
                        shortcutPath = candidate;
                        return true;
                    }
                }
            }
            catch
            {
                // Continue with the next Start menu root.
            }
        }

        return false;
    }
}
