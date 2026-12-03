using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows;
using System.Windows.Interop;
using System.Windows.Media.Imaging;

namespace TaskbarWidgets.Loader.Core;

internal sealed record AppGroupStateItem(
    string ItemId,
    string Label,
    string IconPath,
    string AppId);

internal sealed record AppGroupState(
    string InstanceId,
    string GroupName,
    IReadOnlyList<AppGroupStateItem> Items);

internal static class AppGroupWorker
{
    private static readonly TimeSpan PollInterval = TimeSpan.FromMilliseconds(250);
    private static readonly string ConfigurationPath = Path.Combine(
        AppPaths.DataDirectory,
        "config.json");
    private static readonly string IconCacheDirectory = Path.Combine(
        AppPaths.DataDirectory,
        "Cache",
        "AppGroupIcons");
    private static readonly string LoaderLogPath = Path.Combine(
        AppPaths.LogsDirectory,
        "loader.log");
    private static readonly WidgetStateStore StateStore = new();

    internal static async Task RunAsync(CancellationToken cancellationToken)
    {
        string? lastFingerprint = null;
        string? lastError = null;

        while (!cancellationToken.IsCancellationRequested)
        {
            try
            {
                var (state, status) = BuildState(ConfigurationPath, IconCacheDirectory);
                var fingerprint = BuildFingerprint(state, status);
                if (!string.Equals(fingerprint, lastFingerprint, StringComparison.Ordinal))
                {
                    StateStore.Write(AppGroupConfiguration.WidgetId, state, status);
                    lastFingerprint = fingerprint;
                }
                lastError = null;
            }
            catch (Exception ex)
            {
                if (!string.Equals(lastError, ex.Message, StringComparison.Ordinal))
                {
                    Log($"App Group refresh failed: {ex.Message}");
                    StateStore.Write(
                        AppGroupConfiguration.WidgetId,
                        new AppGroupState("", "Apps", []),
                        "error",
                        "App Group configuration is unavailable.");
                    lastError = ex.Message;
                    lastFingerprint = null;
                }
            }

            await Task.Delay(PollInterval, cancellationToken);
        }
    }

    internal static (AppGroupState State, string Status) BuildState(
        string configPath,
        string iconCacheDirectory)
    {
        if (!File.Exists(configPath))
        {
            return (new AppGroupState("", "Apps", []), "unavailable");
        }

        var configuration = WidgetConfiguration.LoadOrCreate(configPath);
        var instance = configuration.Widgets
            .Where(widget => widget.Enabled &&
                string.Equals(widget.WidgetId, AppGroupConfiguration.WidgetId,
                    StringComparison.OrdinalIgnoreCase))
            .OrderBy(widget => widget.Order)
            .FirstOrDefault();
        if (instance is null)
        {
            return (new AppGroupState("", "Apps", []), "unavailable");
        }

        var definition = AppGroupConfiguration.Parse(instance.Settings);
        var items = new List<AppGroupStateItem>(definition.Items.Count);
        foreach (var item in definition.Items)
        {
            var iconPath = AppGroupIconCache.TryGetOrCreate(
                iconCacheDirectory,
                item,
                out var cachedPath)
                ? cachedPath
                : "";
            items.Add(new AppGroupStateItem(
                item.ItemId,
                item.Label,
                iconPath,
                item.AppId));
        }

        return (new AppGroupState(
            instance.InstanceId,
            definition.GroupName,
            items), "ok");
    }

    private static string BuildFingerprint(AppGroupState state, string status)
    {
        var parts = new List<string>(state.Items.Count + 3)
        {
            status,
            state.InstanceId,
            state.GroupName
        };
        parts.AddRange(state.Items.Select(item =>
            $"{item.ItemId}\u001f{item.Label}\u001f{item.IconPath}\u001f{item.AppId}"));
        return string.Join('\u001e', parts);
    }

    private static void Log(string message)
    {
        try
        {
            Directory.CreateDirectory(AppPaths.LogsDirectory);
            File.AppendAllText(
                LoaderLogPath,
                $"{DateTimeOffset.Now:O} [loader] {message}{Environment.NewLine}");
        }
        catch
        {
            // App Group diagnostics must never stop the loader.
        }
    }
}

internal static class AppGroupIconCache
{
    private const uint ShgfiIcon = 0x00000100;
    private const uint ShgfiLargeIcon = 0x00000000;
    private const uint SiigbfBiggerSizeOk = 0x00000001;
    private const uint SiigbfIconOnly = 0x00000004;
    private const uint CoinitMultiThreaded = 0x0;
    private const uint ProcessQueryLimitedInformation = 0x1000;
    private const uint MaximumApplicationUserModelIdLength = 1024;
    private const uint MaximumWin32PathLength = 32768;
    private const int RpcEChangedMode = unchecked((int)0x80010106);

    internal static bool TryGetOrCreate(
        string cacheDirectory,
        AppGroupItem item,
        out string iconPath)
    {
        iconPath = "";
        if (!string.IsNullOrEmpty(item.AppId))
        {
            try
            {
                Directory.CreateDirectory(cacheDirectory);
                var appIdTargetPath = Path.Combine(cacheDirectory, $"{item.ItemId}.png");
                if (File.Exists(appIdTargetPath) ||
                    TryWriteTaskbarAppIcon(item.AppId, appIdTargetPath))
                {
                    iconPath = Path.GetFullPath(appIdTargetPath);
                    return true;
                }
            }
            catch
            {
                // The native surface will show the label initial as fallback.
            }
            return false;
        }

        if (!AppGroupCommandHandler.TryResolveTarget(item.Target, out var sourcePath))
        {
            return false;
        }

        try
        {
            Directory.CreateDirectory(cacheDirectory);
            var targetPath = Path.Combine(cacheDirectory, $"{item.ItemId}.png");
            if (File.Exists(targetPath) &&
                File.GetLastWriteTimeUtc(targetPath) >= File.GetLastWriteTimeUtc(sourcePath))
            {
                iconPath = Path.GetFullPath(targetPath);
                return true;
            }

            if (!TryWriteShellIcon(sourcePath, targetPath))
            {
                return false;
            }

            iconPath = Path.GetFullPath(targetPath);
            return true;
        }
        catch
        {
            return false;
        }
    }

    private static bool TryWriteTaskbarAppIcon(string appId, string targetPath)
    {
        if (AppGroupLaunchResolver.TryResolveTaskbarAppLaunchTarget(
                appId, out var launchTarget) &&
            TryWriteShellIcon(launchTarget, targetPath))
        {
            return true;
        }

        if (TryWriteAppsFolderIcon(appId, targetPath) ||
            TryWriteRunningProcessIcon(appId, targetPath))
        {
            return true;
        }

        return false;
    }

    private static bool TryWriteRunningProcessIcon(string appId, string targetPath)
    {
        foreach (var process in Process.GetProcesses())
        {
            using (process)
            {
                IntPtr processHandle = IntPtr.Zero;
                try
                {
                    processHandle = OpenProcess(
                        ProcessQueryLimitedInformation,
                        inheritHandle: false,
                        process.Id);
                    if (processHandle == IntPtr.Zero ||
                        !TryReadProcessImagePath(processHandle, out var executablePath) ||
                        !File.Exists(executablePath))
                    {
                        continue;
                    }

                    var exactAppIdMatch =
                        TryReadProcessAppId(processHandle, out var processAppId) &&
                        string.Equals(processAppId, appId,
                            StringComparison.OrdinalIgnoreCase);
                    var executableIdentityMatch = string.Equals(
                        AppGroupLaunchResolver.NormalizeIdentityLeaf(Path.GetFileNameWithoutExtension(
                            executablePath)),
                        AppGroupLaunchResolver.NormalizeIdentityLeaf(appId),
                        StringComparison.Ordinal);
                    if (!exactAppIdMatch && !executableIdentityMatch)
                    {
                        continue;
                    }

                    return TryWriteShellIcon(executablePath, targetPath);
                }
                catch
                {
                    // Protected and short-lived processes are expected here.
                }
                finally
                {
                    if (processHandle != IntPtr.Zero)
                    {
                        CloseHandle(processHandle);
                    }
                }
            }
        }

        return false;
    }

    private static bool TryReadProcessAppId(IntPtr processHandle, out string appId)
    {
        appId = "";
        uint capacity = MaximumApplicationUserModelIdLength;
        var buffer = new StringBuilder((int)capacity);
        if (GetApplicationUserModelId(processHandle, ref capacity, buffer) != 0)
        {
            return false;
        }

        appId = buffer.ToString();
        return appId.Length > 0;
    }

    private static bool TryReadProcessImagePath(
        IntPtr processHandle,
        out string executablePath)
    {
        executablePath = "";
        uint capacity = MaximumWin32PathLength;
        var buffer = new StringBuilder((int)capacity);
        if (!QueryFullProcessImageName(processHandle, 0, buffer, ref capacity))
        {
            return false;
        }

        executablePath = buffer.ToString();
        return executablePath.Length > 0;
    }

    private static bool TryWriteShellIcon(string sourcePath, string targetPath)
    {
        var fileInfo = new ShellFileInfo
        {
            DisplayName = "",
            TypeName = ""
        };
        var result = SHGetFileInfo(
            sourcePath,
            0,
            ref fileInfo,
            (uint)Marshal.SizeOf<ShellFileInfo>(),
            ShgfiIcon | ShgfiLargeIcon);
        if (result == IntPtr.Zero || fileInfo.Icon == IntPtr.Zero)
        {
            return false;
        }

        try
        {
            var bitmap = Imaging.CreateBitmapSourceFromHIcon(
                fileInfo.Icon,
                Int32Rect.Empty,
                BitmapSizeOptions.FromWidthAndHeight(32, 32));
            bitmap.Freeze();

            return TryWritePng(bitmap, targetPath);
        }
        finally
        {
            DestroyIcon(fileInfo.Icon);
        }
    }

    private static bool TryWriteAppsFolderIcon(string appId, string targetPath)
    {
        var initializeResult = CoInitializeEx(IntPtr.Zero, CoinitMultiThreaded);
        if (initializeResult < 0 && initializeResult != RpcEChangedMode)
        {
            return false;
        }

        IShellItemImageFactory? imageFactory = null;
        IntPtr bitmapHandle = IntPtr.Zero;
        try
        {
            var interfaceId = typeof(IShellItemImageFactory).GUID;
            var result = SHCreateItemFromParsingName(
                $"shell:AppsFolder\\{appId}",
                IntPtr.Zero,
                ref interfaceId,
                out imageFactory);
            if (result < 0 || imageFactory is null)
            {
                return false;
            }

            result = imageFactory.GetImage(
                new NativeSize { Width = 32, Height = 32 },
                SiigbfBiggerSizeOk | SiigbfIconOnly,
                out bitmapHandle);
            if (result < 0 || bitmapHandle == IntPtr.Zero)
            {
                return false;
            }

            var bitmap = Imaging.CreateBitmapSourceFromHBitmap(
                bitmapHandle,
                IntPtr.Zero,
                Int32Rect.Empty,
                BitmapSizeOptions.FromWidthAndHeight(32, 32));
            bitmap.Freeze();
            return TryWritePng(bitmap, targetPath);
        }
        finally
        {
            if (bitmapHandle != IntPtr.Zero)
            {
                DeleteObject(bitmapHandle);
            }
            if (imageFactory is not null)
            {
                Marshal.FinalReleaseComObject(imageFactory);
            }
            if (initializeResult >= 0)
            {
                CoUninitialize();
            }
        }
    }

    private static bool TryWritePng(BitmapSource bitmap, string targetPath)
    {
        var temporaryPath = $"{targetPath}.{Environment.ProcessId}.{Guid.NewGuid():N}.tmp";
        try
        {
            var encoder = new PngBitmapEncoder();
            encoder.Frames.Add(BitmapFrame.Create(bitmap));
            using (var stream = new FileStream(
                       temporaryPath,
                       FileMode.CreateNew,
                       FileAccess.Write,
                       FileShare.None))
            {
                encoder.Save(stream);
                stream.Flush(flushToDisk: true);
            }

            File.Move(temporaryPath, targetPath, overwrite: true);
            return true;
        }
        finally
        {
            File.Delete(temporaryPath);
        }
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct ShellFileInfo
    {
        public IntPtr Icon;
        public int IconIndex;
        public uint Attributes;

        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)]
        public string DisplayName;

        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 80)]
        public string TypeName;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct NativeSize
    {
        public int Width;
        public int Height;
    }

    [ComImport]
    [Guid("BCC18B79-BA16-442F-80C4-8A59C30C463B")]
    [InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IShellItemImageFactory
    {
        [PreserveSig]
        int GetImage(NativeSize size, uint flags, out IntPtr bitmapHandle);
    }

    [DllImport("shell32.dll", EntryPoint = "SHGetFileInfoW", CharSet = CharSet.Unicode,
        ExactSpelling = true)]
    private static extern IntPtr SHGetFileInfo(
        string path,
        uint fileAttributes,
        ref ShellFileInfo fileInfo,
        uint fileInfoSize,
        uint flags);

    [DllImport("shell32.dll", CharSet = CharSet.Unicode, PreserveSig = true)]
    private static extern int SHCreateItemFromParsingName(
        string path,
        IntPtr bindContext,
        ref Guid interfaceId,
        [MarshalAs(UnmanagedType.Interface)] out IShellItemImageFactory? shellItem);

    [DllImport("ole32.dll", ExactSpelling = true)]
    private static extern int CoInitializeEx(IntPtr reserved, uint concurrencyModel);

    [DllImport("ole32.dll", ExactSpelling = true)]
    private static extern void CoUninitialize();

    [DllImport("kernel32.dll", ExactSpelling = true, SetLastError = true)]
    private static extern IntPtr OpenProcess(
        uint desiredAccess,
        [MarshalAs(UnmanagedType.Bool)] bool inheritHandle,
        int processId);

    [DllImport("kernel32.dll", ExactSpelling = true)]
    private static extern int GetApplicationUserModelId(
        IntPtr processHandle,
        ref uint applicationUserModelIdLength,
        [Out] StringBuilder applicationUserModelId);

    [DllImport("kernel32.dll", EntryPoint = "QueryFullProcessImageNameW",
        CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool QueryFullProcessImageName(
        IntPtr processHandle,
        uint flags,
        [Out] StringBuilder executablePath,
        ref uint size);

    [DllImport("kernel32.dll", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CloseHandle(IntPtr value);

    [DllImport("gdi32.dll", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool DeleteObject(IntPtr value);

    [DllImport("user32.dll", EntryPoint = "DestroyIcon", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool DestroyIcon(IntPtr icon);
}
