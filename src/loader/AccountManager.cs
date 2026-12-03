using System.Diagnostics;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using TaskbarWidgets.Loader.Core;

namespace TaskbarWidgets.Loader;

internal static class AccountManager
{
    private const string DefaultAccountId = "default";
    private static readonly object SyncRoot = new();
    private static readonly object AccountMaterializationRoot = new();
    private static long s_changeVersion;
    private static readonly string LocalAppData =
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
    private static readonly string RoamingAppData =
        Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
    private static readonly string UserProfile =
        Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
    private static readonly IdeTarget[] SupportedIdeTargets =
    [
        new("antigravity", "Antigravity",
            ["Antigravity", "Antigravity IDE"],
            Path.Combine(RoamingAppData, "Antigravity IDE")),
        new("vscode", "Visual Studio Code",
            ["Code"],
            Path.Combine(RoamingAppData, "Code"))
    ];
    private static readonly string AppDirectory = AppPaths.DataDirectory;
    private static readonly string AccountsDirectory = Path.Combine(AppDirectory, "Accounts");
    private static readonly string IdeProfilesDirectory = Path.Combine(AppDirectory, "IdeProfiles");
    private static readonly string WidgetLibrariesDirectory = Path.Combine(AppDirectory, "Legacy", "WidgetLibraries");
    private static readonly string CommandsDirectory = AppPaths.CommandsDirectory;
    private static readonly string LogsDirectory = AppPaths.LogsDirectory;
    private static readonly string SettingsPath = Path.Combine(AppDirectory, "settings.json");
    private static readonly string LogPath = Path.Combine(LogsDirectory, "loader.log");
    private static readonly string SettingsAppPath = Path.Combine(AppPaths.InstallDirectory, "TaskbarWidgets.Settings.exe");
    private static readonly string LoaderPath = Path.Combine(AppPaths.InstallDirectory, "TaskbarWidgets.exe");
    private static readonly string SettingsOpenRequestPath =
        Path.Combine(AppPaths.RuntimeDirectory, "settings-open-request.json");
    private static readonly HashSet<string> SystemWidgetIds = new(StringComparer.OrdinalIgnoreCase)
    {
        "system-cpu", "system-storage", "system-network", "system-memory", DiskUsageWorker.Id
    };
    private static readonly string RealCodexHome = Path.Combine(UserProfile, ".codex");
    private static readonly string MaterializedAccountPath =
        Path.Combine(AppDirectory, "active-codex-account.txt");

    public static void Initialize()
    {
        Directory.CreateDirectory(AppDirectory);
        Directory.CreateDirectory(AccountsDirectory);
        Directory.CreateDirectory(IdeProfilesDirectory);
        Directory.CreateDirectory(WidgetLibrariesDirectory);
        Directory.CreateDirectory(CommandsDirectory);
        Directory.CreateDirectory(LogsDirectory);

        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            if (settings.Accounts.Count == 0)
            {
                settings.Accounts.Add(CreateDefaultAccount());
            }

            if (string.IsNullOrWhiteSpace(settings.ActiveAccountId) ||
                settings.Accounts.All(account => account.Id != settings.ActiveAccountId))
            {
                settings.ActiveAccountId = settings.Accounts[0].Id;
            }

            RefreshAccountEmailsUnlocked(settings);
            WriteSettingsUnlocked(settings);
        }

        EnsureReloadKeybindingsForKnownProfiles();
    }

    public static long GetChangeVersion() => Interlocked.Read(ref s_changeVersion);

    public static AccountSnapshot GetActiveAccount()
    {
        Initialize();

        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            var account = settings.Accounts.FirstOrDefault(item =>
                string.Equals(item.Id, settings.ActiveAccountId, StringComparison.OrdinalIgnoreCase)) ??
                          settings.Accounts.FirstOrDefault() ??
                          CreateDefaultAccount();
            var codexHome = ResolveCodexHome(account, ReadMaterializedAccountId());

            return new AccountSnapshot(
                account.Id,
                account.Label,
                codexHome,
                account.AutoStartRateLimitWindow,
                account.AutoStartScheduledResetAtUnix,
                account.AutoStartLastAttemptedResetAtUnix,
                account.AutoStartLastEmptyWindowAttemptAtUnix);
        }
    }

    public static IReadOnlyList<AccountSnapshot> GetAccounts()
    {
        Initialize();

        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            var materializedAccountId = ReadMaterializedAccountId();
            return settings.Accounts
                .Select(account =>
                {
                    return new AccountSnapshot(
                        account.Id,
                        account.Label,
                        ResolveCodexHome(account, materializedAccountId),
                        account.AutoStartRateLimitWindow,
                        account.AutoStartScheduledResetAtUnix,
                        account.AutoStartLastAttemptedResetAtUnix,
                        account.AutoStartLastEmptyWindowAttemptAtUnix);
                })
                .ToArray();
        }
    }

    public static void SetAccountRateLimitText(string accountId, string rateLimitText)
    {
        Directory.CreateDirectory(AppDirectory);

        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            var account = settings.Accounts.FirstOrDefault(item =>
                string.Equals(item.Id, accountId, StringComparison.OrdinalIgnoreCase));
            if (account is null)
            {
                return;
            }

            rateLimitText = rateLimitText.Trim();
            if (string.Equals(account.RateLimitText, rateLimitText,
                    StringComparison.Ordinal))
            {
                return;
            }

            account.RateLimitText = rateLimitText;
            WriteSettingsUnlocked(settings);
        }
    }

    public static void ObserveAutoStartRateLimitWindow(
        string accountId,
        long? observedResetAtUnix)
    {
        if (observedResetAtUnix is null or <= 0)
        {
            return;
        }

        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            var account = settings.Accounts.FirstOrDefault(item =>
                string.Equals(item.Id, accountId, StringComparison.OrdinalIgnoreCase));
            if (account is null || !account.AutoStartRateLimitWindow)
            {
                return;
            }

            var selected = CodexRateLimitAutoStartPolicy.SelectSchedule(
                account.AutoStartScheduledResetAtUnix,
                account.AutoStartLastAttemptedResetAtUnix,
                observedResetAtUnix.Value,
                DateTimeOffset.UtcNow.ToUnixTimeSeconds());
            if (selected == account.AutoStartScheduledResetAtUnix)
            {
                return;
            }

            account.AutoStartScheduledResetAtUnix = selected;
            WriteSettingsUnlocked(settings);
        }
    }

    public static bool TryClaimAutoStartRateLimitWindow(
        string accountId,
        long expectedResetAtUnix)
    {
        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            var account = settings.Accounts.FirstOrDefault(item =>
                string.Equals(item.Id, accountId, StringComparison.OrdinalIgnoreCase));
            if (account is null ||
                !account.AutoStartRateLimitWindow ||
                expectedResetAtUnix <= 0 ||
                account.AutoStartScheduledResetAtUnix != expectedResetAtUnix ||
                account.AutoStartLastAttemptedResetAtUnix >= expectedResetAtUnix)
            {
                return false;
            }

            // Claim before launching Codex. A crash or failed launch must not send
            // the same synthetic message twice for one quota window.
            account.AutoStartLastAttemptedResetAtUnix = expectedResetAtUnix;
            WriteSettingsUnlocked(settings);
            return true;
        }
    }

    public static bool TryClaimAutoStartEmptyWindow(
        string accountId,
        long expectedLastAttemptAtUnix,
        long attemptedAtUnix)
    {
        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            var account = settings.Accounts.FirstOrDefault(item =>
                string.Equals(item.Id, accountId, StringComparison.OrdinalIgnoreCase));
            if (account is null ||
                !account.AutoStartRateLimitWindow ||
                attemptedAtUnix <= 0 ||
                account.AutoStartLastEmptyWindowAttemptAtUnix != expectedLastAttemptAtUnix)
            {
                return false;
            }

            // Claim before launching Codex. The policy applies the full-window
            // cooldown; this durable timestamp prevents repeated zero-usage sends.
            account.AutoStartLastEmptyWindowAttemptAtUnix = attemptedAtUnix;
            WriteSettingsUnlocked(settings);
            return true;
        }
    }

    public static void MarkAutoStartRateLimitWindowSucceeded(
        string accountId,
        long resetAtUnix)
    {
        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            var account = settings.Accounts.FirstOrDefault(item =>
                string.Equals(item.Id, accountId, StringComparison.OrdinalIgnoreCase));
            if (account is null || account.AutoStartLastSucceededResetAtUnix >= resetAtUnix)
            {
                return;
            }

            account.AutoStartLastSucceededResetAtUnix = resetAtUnix;
            WriteSettingsUnlocked(settings);
        }
    }

    public static void ReportAutoStartRateLimitWindowResult(
        string accountId,
        long resetAtUnix,
        bool success,
        string? error)
    {
        var result = success ? "completed" : $"failed: {error}";
        Log($"Codex quota-window auto-start {result}; account={accountId}; resetAt={resetAtUnix}");
    }

    public static void ReportAutoStartRateLimitWindowOutput(
        string accountId,
        long resetAtUnix,
        string stdout,
        string stderr)
    {
        static string Encode(string value) =>
            JsonSerializer.Serialize(string.IsNullOrWhiteSpace(value) ? "<empty>" : value);

        Log($"Codex quota-window auto-start output; account={accountId}; " +
            $"resetAt={resetAtUnix}; stdout={Encode(stdout)}; stderr={Encode(stderr)}");
    }

    public static async Task RunCommandWatcherAsync(CancellationToken cancellationToken)
    {
        Initialize();
        var nextEmailRefresh = DateTimeOffset.MinValue;
        using var commandSignal = new SemaphoreSlim(0, 1);
        void SignalCommand(object? _, FileSystemEventArgs __)
        {
            try
            {
                commandSignal.Release();
            }
            catch (SemaphoreFullException)
            {
            }
        }
        using var watcher = new FileSystemWatcher(CommandsDirectory, "*.json")
        {
            NotifyFilter = NotifyFilters.FileName |
                           NotifyFilters.LastWrite |
                           NotifyFilters.Size
        };
        watcher.Changed += SignalCommand;
        watcher.Created += SignalCommand;
        watcher.Renamed += (sender, args) => SignalCommand(sender, args);
        watcher.EnableRaisingEvents = true;

        while (!cancellationToken.IsCancellationRequested)
        {
            try
            {
                if (DateTimeOffset.UtcNow >= nextEmailRefresh)
                {
                    RefreshAccountEmails();
                    nextEmailRefresh = DateTimeOffset.UtcNow.AddSeconds(30);
                }
                foreach (var commandPath in Directory.EnumerateFiles(CommandsDirectory, "*.json")
                             .OrderBy(path => path, StringComparer.OrdinalIgnoreCase))
                {
                    cancellationToken.ThrowIfCancellationRequested();
                    ProcessCommandFile(commandPath);
                }
            }
            catch (Exception ex)
            {
                Log($"Account command watcher error: {ex.Message}");
            }

            var wait = nextEmailRefresh - DateTimeOffset.UtcNow;
            if (wait <= TimeSpan.Zero || wait > TimeSpan.FromSeconds(30))
            {
                wait = TimeSpan.FromSeconds(30);
            }
            await commandSignal.WaitAsync(wait, cancellationToken);
        }
    }

    private static void ProcessCommandFile(string path)
    {
        try
        {
            var node = JsonNode.Parse(File.ReadAllText(path, Encoding.UTF8));
            var schemaVersion = node?["schemaVersion"]?.GetValue<int?>() ?? 0;
            var commandId = node?["commandId"]?.GetValue<string>() ?? "";
            var createdAtUnix = node?["createdAtUnix"]?.GetValue<long?>() ?? 0;
            var command = node?["action"]?.GetValue<string>() ?? "";
            JsonElement? commandArguments = node?["arguments"] is JsonNode argumentNode
                ? JsonSerializer.SerializeToElement(argumentNode)
                : null;
            var envelope = new WidgetCommand(
                schemaVersion,
                commandId,
                node?["widgetId"]?.GetValue<string>(),
                command,
                commandArguments,
                createdAtUnix);
            if (!WidgetCommandValidator.IsValid(
                    envelope, DateTimeOffset.UtcNow.ToUnixTimeSeconds()))
            {
                Log($"Invalid or stale command ignored: {Path.GetFileName(path)}");
                return;
            }
            if (string.Equals(command, "addAccount", StringComparison.OrdinalIgnoreCase))
            {
                AddAccountAndStartLogin();
            }
            else if (string.Equals(command, "loginActiveAccount", StringComparison.OrdinalIgnoreCase))
            {
                LoginActiveAccount();
            }
            else if (string.Equals(command, "deleteActiveAccount", StringComparison.OrdinalIgnoreCase))
            {
                DeleteActiveAccount();
            }
            else if (string.Equals(command, "deleteAccount", StringComparison.OrdinalIgnoreCase))
            {
                var accountId = node?["accountId"]?.GetValue<string>();
                DeleteActiveAccount(accountId);
            }
            else if (string.Equals(command, "switchAccount", StringComparison.OrdinalIgnoreCase))
            {
                var accountId = node?["accountId"]?.GetValue<string>();
                if (!string.IsNullOrWhiteSpace(accountId))
                {
                    SwitchAccount(accountId);
                }
            }
            else if (string.Equals(command, "restartIde", StringComparison.OrdinalIgnoreCase))
            {
                RestartRunningIdeWithActiveAccount();
            }
            else if (string.Equals(command, "toggleAutoStartRateLimitWindow",
                         StringComparison.OrdinalIgnoreCase))
            {
                var accountId = node?["accountId"]?.GetValue<string>();
                ToggleAutoStartRateLimitWindow(accountId);
            }
            else if (string.Equals(command, "openSettings", StringComparison.OrdinalIgnoreCase))
            {
                OpenSettingsApp(envelope.WidgetId);
            }
            else if (string.Equals(command, "settingsTelemetryError", StringComparison.OrdinalIgnoreCase))
            {
                var arguments = node?["arguments"] as JsonObject;
                TelemetryReporter.Instance.RecordSettingsError(arguments?["kind"]?.GetValue<string>());
            }
            else if (string.Equals(command, "openTaskManager", StringComparison.OrdinalIgnoreCase))
            {
                OpenTaskManager();
            }
            else if (string.Equals(command, "mediaToggle", StringComparison.OrdinalIgnoreCase))
            {
                MediaWorker.RequestToggle();
            }
            else if (string.Equals(command, "mediaPrevious", StringComparison.OrdinalIgnoreCase))
            {
                MediaWorker.RequestPrevious();
            }
            else if (string.Equals(command, "mediaNext", StringComparison.OrdinalIgnoreCase))
            {
                MediaWorker.RequestNext();
            }
            else if (string.Equals(command, "communityInvoke", StringComparison.OrdinalIgnoreCase))
            {
                var arguments = node?["arguments"] as JsonObject;
                var instanceId = arguments?["instanceId"]?.GetValue<string>();
                var action = arguments?["action"]?.GetValue<string>() ?? "";
                var value = arguments?["value"]?.DeepClone();
                if (!CommunityFullTrustSupervisor.TryDispatch(
                        envelope.WidgetId,
                        instanceId,
                        action,
                        value))
                {
                    Log($"Rejected community action '{action}' for {envelope.WidgetId}.");
                }
            }
            else if (string.Equals(
                         command,
                         AppGroupConfiguration.LaunchAction,
                         StringComparison.OrdinalIgnoreCase))
            {
                var configPath = Path.Combine(AppPaths.DataDirectory, "config.json");
                if (!AppGroupConfiguration.TryReadLaunchItemId(
                        envelope.Arguments, out var itemId) ||
                    !AppGroupCommandHandler.TryLaunch(
                        configPath, envelope.WidgetId, itemId))
                {
                    Log($"Invalid App Group launch command ignored: {Path.GetFileName(path)}");
                }
            }
            else if (string.Equals(
                         command,
                         AppGroupConfiguration.AddTaskbarItemAction,
                         StringComparison.OrdinalIgnoreCase))
            {
                var configPath = Path.Combine(AppPaths.DataDirectory, "config.json");
                if (!AppGroupConfiguration.TryReadAddTaskbarItem(
                        envelope.Arguments, out var item) ||
                    !AppGroupMembershipCommandHandler.TryAdd(
                        configPath, envelope.WidgetId, item))
                {
                    Log($"Invalid App Group add command ignored: {Path.GetFileName(path)}");
                }
            }
            else if (string.Equals(
                         command,
                         AppGroupConfiguration.RemoveTaskbarItemAction,
                         StringComparison.OrdinalIgnoreCase))
            {
                var configPath = Path.Combine(AppPaths.DataDirectory, "config.json");
                if (!AppGroupConfiguration.TryReadRemoveItemId(
                        envelope.Arguments, out var itemId) ||
                    !AppGroupMembershipCommandHandler.TryRemove(
                        configPath, envelope.WidgetId, itemId))
                {
                    Log($"Invalid App Group remove command ignored: {Path.GetFileName(path)}");
                }
            }
            else if (string.Equals(command, TaskbarFolderCommandContract.GroupAction,
                         StringComparison.OrdinalIgnoreCase))
            {
                if (!TaskbarFolderCommandContract.TryReadGroupArgument(
                        envelope.Arguments, out var argument) ||
                    !TaskbarFolderService.TryGroup(argument))
                {
                    Log($"Invalid taskbar folder group command ignored: {Path.GetFileName(path)}");
                }
            }
            else if (string.Equals(command, TaskbarFolderCommandContract.RemoveAction,
                         StringComparison.OrdinalIgnoreCase))
            {
                if (!TaskbarFolderCommandContract.TryReadMemberArgument(
                        envelope.Arguments, out var folderId, out var appKey) ||
                    !TaskbarFolderService.TryRemove(folderId, appKey))
                {
                    Log($"Invalid taskbar folder remove command ignored: {Path.GetFileName(path)}");
                }
            }
            else if (string.Equals(command, TaskbarFolderCommandContract.LaunchAction,
                         StringComparison.OrdinalIgnoreCase))
            {
                if (!TaskbarFolderCommandContract.TryReadMemberArgument(
                        envelope.Arguments, out var folderId, out var appKey) ||
                    !TaskbarFolderService.TryLaunch(folderId, appKey))
                {
                    Log($"Invalid taskbar folder launch command ignored: {Path.GetFileName(path)}");
                }
            }
            else if (string.Equals(command, TaskbarFolderCommandContract.SetEnabledAction,
                         StringComparison.OrdinalIgnoreCase))
            {
                if (!TaskbarFolderCommandContract.TryReadEnabled(envelope.Arguments, out var enabled) ||
                    !TaskbarFolderService.TrySetEnabled(enabled))
                {
                    Log($"Invalid taskbar folder toggle command ignored: {Path.GetFileName(path)}");
                }
            }
            else if (string.Equals(command, TaskbarFolderCommandContract.ClearAction,
                         StringComparison.OrdinalIgnoreCase) &&
                     !TaskbarFolderService.TryClear())
            {
                Log($"Taskbar folder clear command failed: {Path.GetFileName(path)}");
            }
            else if (string.Equals(command, "moveWidget", StringComparison.OrdinalIgnoreCase))
            {
                var anchorPercent = node?["positionPct"]?.GetValue<int?>();
                var offsetPx = node?["offsetPx"]?.GetValue<int?>();
                var configPath = Path.Combine(AppPaths.DataDirectory, "config.json");
                if (!WidgetPositionCommandHandler.TryApply(
                        configPath, envelope.WidgetId, anchorPercent, offsetPx))
                {
                    Log($"Invalid widget move command ignored: {Path.GetFileName(path)}");
                }
            }
            else if (string.Equals(command, "disableWidget", StringComparison.OrdinalIgnoreCase))
            {
                var configPath = Path.Combine(AppPaths.DataDirectory, "config.json");
                var configuration = WidgetConfiguration.LoadOrCreate(configPath);
                var instance = configuration.Widgets.FirstOrDefault(widget =>
                    string.Equals(widget.InstanceId, envelope.WidgetId, StringComparison.OrdinalIgnoreCase));
                if (instance is not null)
                {
                    instance.Enabled = false;
                    configuration.Save(configPath);
                }
            }
            else if (string.Equals(command, "quit", StringComparison.OrdinalIgnoreCase))
            {
                QuitTaskbarWidgets();
            }
            else
            {
                Log($"Unknown account command ignored: {command}");
            }
        }
        catch (Exception ex)
        {
            Log($"Failed to process account command {Path.GetFileName(path)}: {ex.Message}");
        }
        finally
        {
            try
            {
                File.Delete(path);
            }
            catch
            {
                // Best effort. A stale command can be retried or overwritten later.
            }
        }
    }

    private static void AddAccountAndStartLogin()
    {
        AccountSettings.Account account;
        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            var number = settings.Accounts.Count(account => account.Id.StartsWith("account", StringComparison.OrdinalIgnoreCase)) + 1;
            string id;
            do
            {
                id = $"account{number++}";
            }
            while (settings.Accounts.Any(item => string.Equals(item.Id, id, StringComparison.OrdinalIgnoreCase)));

            account = new AccountSettings.Account
            {
                Id = id,
                Label = $"Account {settings.Accounts.Count + 1}",
                CodexHome = Path.Combine(AccountsDirectory, id, "codex")
            };
            Directory.CreateDirectory(account.CodexHome);
            settings.Accounts.Add(account);
            settings.ActiveAccountId = account.Id;
            WriteSettingsUnlocked(settings);
        }

        NotifyChanged();
        StartCodexLogin(account);
        Log($"Added Codex account profile: {account.Id}");
    }

    private static void OpenWidgetLibrariesFolder()
    {
        Directory.CreateDirectory(WidgetLibrariesDirectory);
        var readmePath = Path.Combine(WidgetLibrariesDirectory, "README.txt");
        if (!File.Exists(readmePath))
        {
            File.WriteAllText(
                readmePath,
                "TaskbarWidgets widget design packs will live in this folder." +
                Environment.NewLine +
                "The current build includes built-in Codex Status and Static Weather designs." +
                Environment.NewLine,
                Encoding.UTF8);
        }

        Process.Start(new ProcessStartInfo
        {
            FileName = WidgetLibrariesDirectory,
            UseShellExecute = true
        });
        Log($"Opened widget libraries folder: {WidgetLibrariesDirectory}");
    }

    internal static void OpenSettingsApp(string? widgetId = null)
    {
        if (!File.Exists(SettingsAppPath))
        {
            Log($"Settings app was not found: {SettingsAppPath}");
            return;
        }

        if (!string.IsNullOrWhiteSpace(widgetId))
        {
            if (!SystemWidgetIds.Contains(widgetId) && !CommunityWidgetRegistry.IsInstalled(widgetId))
            {
                Log($"Settings deep link ignored for unknown widget: {widgetId}");
                widgetId = null;
            }
            else
            {
                AtomicJson.Write(
                    SettingsOpenRequestPath,
                    new SettingsOpenRequest(
                        1,
                        Guid.NewGuid().ToString("N"),
                        widgetId,
                        DateTimeOffset.UtcNow.ToUnixTimeSeconds()),
                    WidgetConfiguration.JsonOptions());
            }
        }

        using var settings = Process.Start(new ProcessStartInfo
        {
            FileName = SettingsAppPath,
            WorkingDirectory = AppPaths.InstallDirectory,
            UseShellExecute = true
        });
        Log($"Requested settings window: {SettingsAppPath}");
    }

    private static void OpenTaskManager()
    {
        try
        {
            Process.Start(new ProcessStartInfo
            {
                FileName = "taskmgr.exe",
                UseShellExecute = true
            });
            Log("Opened Windows Task Manager");
        }
        catch (Exception ex)
        {
            Log($"Failed to open Task Manager: {ex.Message}");
        }
    }

    private static void QuitTaskbarWidgets()
    {
        var exe = File.Exists(LoaderPath)
            ? LoaderPath
            : Environment.ProcessPath ?? Process.GetCurrentProcess().MainModule?.FileName;
        if (string.IsNullOrWhiteSpace(exe))
        {
            Log("Quit command ignored: loader path could not be resolved");
            return;
        }

        Process.Start(new ProcessStartInfo
        {
            FileName = exe,
            WorkingDirectory = AppDirectory,
            UseShellExecute = false,
            CreateNoWindow = true,
            ArgumentList = { "--detach" }
        });
        Log("Quit command requested loader detach");
    }

    private sealed record SettingsOpenRequest(
        int SchemaVersion,
        string RequestId,
        string WidgetId,
        long CreatedAtUnix);

    private static void DeleteActiveAccount(string? requestedAccountId = null)
    {
        AccountSettings.Account? accountToDelete = null;
        AccountSettings.Account? fallbackAccount = null;

        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            var targetAccountId = string.IsNullOrWhiteSpace(requestedAccountId)
                ? settings.ActiveAccountId
                : requestedAccountId;
            accountToDelete = settings.Accounts.FirstOrDefault(item =>
                string.Equals(item.Id, targetAccountId,
                    StringComparison.OrdinalIgnoreCase));

            if (accountToDelete is null)
            {
                Log("Delete active Codex account ignored: no active account found");
                return;
            }

            if (string.Equals(accountToDelete.Id, DefaultAccountId,
                    StringComparison.OrdinalIgnoreCase))
            {
                Log("Delete active Codex account ignored: default account cannot be deleted");
                return;
            }

            fallbackAccount = settings.Accounts.FirstOrDefault(item =>
                string.Equals(item.Id, DefaultAccountId,
                    StringComparison.OrdinalIgnoreCase)) ?? CreateDefaultAccount();

            settings.Accounts.RemoveAll(item =>
                string.Equals(item.Id, accountToDelete.Id,
                    StringComparison.OrdinalIgnoreCase));
            if (settings.Accounts.Count == 0)
            {
                settings.Accounts.Add(fallbackAccount);
            }
            else if (settings.Accounts.All(item =>
                         !string.Equals(item.Id, fallbackAccount.Id,
                             StringComparison.OrdinalIgnoreCase)))
            {
                settings.Accounts.Insert(0, fallbackAccount);
            }

            settings.ActiveAccountId = fallbackAccount.Id;
            RefreshAccountEmailsUnlocked(settings);
            WriteSettingsUnlocked(settings);
        }

        if (string.Equals(ReadMaterializedAccountId(), accountToDelete.Id,
                StringComparison.OrdinalIgnoreCase))
        {
            MaterializeCodexAccount(new AccountSnapshot(
                fallbackAccount.Id,
                fallbackAccount.Label,
                ExpandPath(fallbackAccount.CodexHome)));
        }

        DeleteDirectoryBestEffort(
            Path.Combine(AccountsDirectory, SanitizePathSegment(accountToDelete.Id)));
        DeleteDirectoryBestEffort(GetIdeProfilePath(new AccountSnapshot(
            accountToDelete.Id,
            accountToDelete.Label,
            ExpandPath(accountToDelete.CodexHome))));
        NotifyChanged();
        Log($"Deleted Codex account profile: {accountToDelete.Id}");
    }

    private static void LoginActiveAccount()
    {
        AccountSettings.Account? account;
        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            account = settings.Accounts.FirstOrDefault(item =>
                string.Equals(item.Id, settings.ActiveAccountId,
                    StringComparison.OrdinalIgnoreCase));
        }

        if (account is null)
        {
            Log("Login active Codex account ignored: no active account found");
            return;
        }

        StartCodexLogin(account);
        Log($"Started login for active Codex account profile: {account.Id}");
    }

    private static void ToggleAutoStartRateLimitWindow(string? requestedAccountId)
    {
        string accountId;
        bool enabled;
        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            accountId = string.IsNullOrWhiteSpace(requestedAccountId)
                ? settings.ActiveAccountId
                : requestedAccountId;
            var account = settings.Accounts.FirstOrDefault(item =>
                string.Equals(item.Id, accountId, StringComparison.OrdinalIgnoreCase));
            if (account is null)
            {
                Log($"Auto-start toggle ignored, unknown account: {accountId}");
                return;
            }

            enabled = !account.AutoStartRateLimitWindow;
            account.AutoStartRateLimitWindow = enabled;
            if (!enabled)
            {
                account.AutoStartScheduledResetAtUnix = 0;
                account.AutoStartLastEmptyWindowAttemptAtUnix = 0;
            }
            WriteSettingsUnlocked(settings);
        }

        NotifyChanged();
        Log($"Codex quota-window auto-start {(enabled ? "enabled" : "disabled")}: {accountId}");
    }

    private static void SwitchAccount(string accountId)
    {
        AccountSnapshot targetAccount;
        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            var account = settings.Accounts.FirstOrDefault(item =>
                string.Equals(item.Id, accountId, StringComparison.OrdinalIgnoreCase));
            if (account is null)
            {
                Log($"Switch account ignored, unknown id: {accountId}");
                return;
            }

            targetAccount = new AccountSnapshot(
                account.Id,
                account.Label,
                ExpandPath(account.CodexHome));
        }

        // Do not publish the selection until the shared Codex authentication
        // file has been replaced successfully. This keeps CLI and IDE clients
        // aligned with the account shown by the widget.
        if (!MaterializeCodexAccount(targetAccount))
        {
            Log($"Switch account aborted: failed to materialize {accountId}");
            return;
        }

        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            if (settings.Accounts.All(account =>
                    !string.Equals(account.Id, accountId, StringComparison.OrdinalIgnoreCase)))
            {
                Log($"Switch account aborted because the profile disappeared: {accountId}");
                return;
            }

            settings.ActiveAccountId = targetAccount.Id;
            WriteSettingsUnlocked(settings);
        }

        NotifyChanged();
        Log($"Active Codex account switched: {accountId}");
    }

    private static void StartCodexLogin(AccountSettings.Account account)
    {
        var codexHome = ExpandPath(account.CodexHome);
        Directory.CreateDirectory(codexHome);

        var escapedHome = codexHome.Replace("'", "''");
        var info = new ProcessStartInfo
        {
            FileName = "powershell.exe",
            Arguments = $"-NoExit -ExecutionPolicy Bypass -Command \"$env:CODEX_HOME='{escapedHome}'; $env:CODEX_SQLITE_HOME='{escapedHome}'; Write-Host 'TaskbarWidgets Codex account login: choose the target account in the browser flow.'; codex login\"",
            UseShellExecute = true,
            WindowStyle = ProcessWindowStyle.Normal
        };

        try
        {
            Process.Start(info);
        }
        catch (Exception ex)
        {
            Log($"Failed to start codex login for {account.Id}: {ex.Message}");
        }
    }

    private static void RestartRunningIdeWithActiveAccount()
    {
        var activeAccount = GetActiveAccount();
        if (!MaterializeCodexAccount(activeAccount))
        {
            Log($"Restart IDE aborted: failed to materialize Codex account {activeAccount.Id}");
            return;
        }

        var windows = GetRunningIdeWindows();
        if (windows.Count == 0)
        {
            Log($"Restart IDE skipped: no supported IDE window is running for account {activeAccount.Id}");
            return;
        }

        foreach (var target in windows.Select(window => window.Target).DistinctBy(target => target.Id))
        {
            EnsureIdeReloadKeybinding(target.DefaultProfilePath);
        }

        var successes = 0;
        foreach (var window in windows)
        {
            if (SendReloadShortcutToIdeWindow(
                    window.ProcessId,
                    activeAccount,
                    window.Target.DisplayName))
            {
                successes++;
                Log($"Sent {window.Target.DisplayName} reload shortcut for Codex account {activeAccount.Id}: pid={window.ProcessId}; title={window.Title}");
                Thread.Sleep(600);
            }
        }

        Log($"Restart IDE completed for Codex account {activeAccount.Id}: {successes}/{windows.Count} supported window(s) reloaded");
    }

    private static IReadOnlyList<RunningIdeWindow> GetRunningIdeWindows()
    {
        var windows = new List<RunningIdeWindow>();
        var seenProcessIds = new HashSet<int>();
        foreach (var target in SupportedIdeTargets)
        foreach (var processName in target.ProcessNames)
        foreach (var process in Process.GetProcessesByName(processName))
        {
            using (process)
            {
                try
                {
                    if (!process.HasExited &&
                        process.MainWindowHandle != IntPtr.Zero &&
                        seenProcessIds.Add(process.Id))
                    {
                        windows.Add(new RunningIdeWindow(
                            target,
                            process.Id,
                            process.MainWindowTitle ?? ""));
                    }
                }
                catch
                {
                    // IDE processes can exit while their windows are enumerated.
                }
            }
        }

        return windows;
    }

    private static bool WaitForAntigravityMainWindowsToClose(TimeSpan timeout)
    {
        var deadline = DateTimeOffset.UtcNow.Add(timeout);
        while (DateTimeOffset.UtcNow < deadline)
        {
            var mainWindows = GetAntigravityProcesses()
                .Where(process => process.MainWindowHandle != IntPtr.Zero)
                .ToArray();
            if (mainWindows.Length == 0)
            {
                return true;
            }

            DisposeProcesses(mainWindows);
            Thread.Sleep(500);
        }

        var remainingMainWindows = GetAntigravityProcesses()
            .Where(process => process.MainWindowHandle != IntPtr.Zero)
            .ToArray();
        foreach (var process in remainingMainWindows)
        {
            try
            {
                Log($"Antigravity main window still open: pid={process.Id}");
            }
            catch
            {
                // Ignore logging races during shutdown.
            }
        }

        DisposeProcesses(remainingMainWindows);
        return false;
    }

    private static void TerminateRemainingAntigravityHelpers()
    {
        var helpers = GetAntigravityProcesses()
            .Where(process => process.MainWindowHandle == IntPtr.Zero)
            .ToArray();
        if (helpers.Length == 0)
        {
            return;
        }

        foreach (var process in helpers)
        {
            try
            {
                if (process.HasExited)
                {
                    continue;
                }

                Log($"Terminating Antigravity helper before account restart: pid={process.Id}");
                process.Kill(entireProcessTree: true);
            }
            catch (InvalidOperationException)
            {
                // Process already exited.
            }
            catch (Exception ex)
            {
                Log($"Failed to terminate Antigravity helper pid={process.Id}: {ex.Message}");
            }
        }

        var deadline = DateTimeOffset.UtcNow.AddSeconds(10);
        foreach (var process in helpers)
        {
            try
            {
                var remaining = deadline - DateTimeOffset.UtcNow;
                if (remaining > TimeSpan.Zero && !process.HasExited)
                {
                    process.WaitForExit((int)Math.Min(remaining.TotalMilliseconds, int.MaxValue));
                }
            }
            catch
            {
                // Best effort. The next launch should still get a clean profile
                // if Electron's singleton helper has exited.
            }
        }

        DisposeProcesses(helpers);
    }

    private static void TerminateAllAntigravityProcesses(string reason)
    {
        var processes = GetAntigravityProcesses().ToArray();
        if (processes.Length == 0)
        {
            return;
        }

        foreach (var process in processes)
        {
            try
            {
                if (process.HasExited)
                {
                    continue;
                }

                Log($"Terminating Antigravity process before relaunch ({reason}): pid={process.Id}");
                process.Kill(entireProcessTree: true);
            }
            catch (InvalidOperationException)
            {
                // Process already exited.
            }
            catch (Exception ex)
            {
                Log($"Failed to terminate Antigravity process pid={process.Id}: {ex.Message}");
            }
        }

        var deadline = DateTimeOffset.UtcNow.AddSeconds(15);
        foreach (var process in processes)
        {
            try
            {
                var remaining = deadline - DateTimeOffset.UtcNow;
                if (remaining > TimeSpan.Zero && !process.HasExited)
                {
                    process.WaitForExit((int)Math.Min(remaining.TotalMilliseconds, int.MaxValue));
                }
            }
            catch
            {
                // Best effort. The direct launch fallback below is still attempted.
            }
        }

        DisposeProcesses(processes);
    }

    private static string? TryGetProcessPath(Process process)
    {
        try
        {
            return process.MainModule?.FileName;
        }
        catch
        {
            return null;
        }
    }

    private static bool IsAccountScopedCodexAppServer(string path)
    {
        var normalized = path.Replace('/', '\\');
        return normalized.Contains("\\.antigravity-ide\\extensions\\openai.chatgpt-",
                   StringComparison.OrdinalIgnoreCase) ||
               normalized.Contains("\\npm\\node_modules\\@openai\\codex\\",
                   StringComparison.OrdinalIgnoreCase);
    }

    private static void DisposeProcesses(IEnumerable<Process> processes)
    {
        foreach (var process in processes)
        {
            process.Dispose();
        }
    }

    private static IEnumerable<Process> GetAntigravityProcesses()
    {
        var antigravity = SupportedIdeTargets.First(target =>
            string.Equals(target.Id, "antigravity", StringComparison.Ordinal));
        foreach (var processName in antigravity.ProcessNames)
        {
            foreach (var process in Process.GetProcessesByName(processName))
            {
                yield return process;
            }
        }
    }

    private static string? FindAntigravityExecutable()
    {
        foreach (var path in GetKnownAntigravityExecutablePaths())
        {
            if (File.Exists(path))
            {
                return path;
            }
        }

        foreach (var process in GetAntigravityProcesses())
        {
            using (process)
            {
                try
                {
                    var path = process.MainModule?.FileName;
                    if (!string.IsNullOrWhiteSpace(path) && File.Exists(path))
                    {
                        return path;
                    }
                }
                catch
                {
                    // Try the default install location below.
                }
            }
        }

        return null;
    }

    private static void StartAntigravity(string idePath, AccountSnapshot account)
    {
        var ideProfile = GetIdeProfilePath(account);
        Directory.CreateDirectory(RealCodexHome);
        Directory.CreateDirectory(ideProfile);
        EnsureIdeReloadKeybinding(ideProfile);

        if (LaunchAntigravityWithProfile(idePath, account, ideProfile, "primary") &&
            WaitForAntigravityMainWindowToOpen(idePath, TimeSpan.FromSeconds(20)))
        {
            return;
        }

        Log($"Antigravity did not show a main window after primary launch for account {account.Id}; retrying");
        Thread.Sleep(2500);
        if (LaunchAntigravityFromShell(idePath, account, ideProfile, "retry") &&
            WaitForAntigravityMainWindowToOpen(idePath, TimeSpan.FromSeconds(20)))
        {
            return;
        }

        Log($"Antigravity launch did not produce a visible main window for account {account.Id}");
    }

    private static bool LaunchAntigravityWithProfile(string idePath,
                                                     AccountSnapshot account,
                                                     string ideProfile,
                                                     string attempt)
    {
        var info = new ProcessStartInfo
        {
            FileName = idePath,
            UseShellExecute = false,
            WorkingDirectory = Path.GetDirectoryName(idePath) ?? AppDirectory,
            WindowStyle = ProcessWindowStyle.Normal
        };
        info.ArgumentList.Add("--user-data-dir");
        info.ArgumentList.Add(ideProfile);
        info.Environment["CODEX_HOME"] = RealCodexHome;
        info.Environment["CODEX_SQLITE_HOME"] = RealCodexHome;

        try
        {
            var process = Process.Start(info);
            Log($"Started Antigravity ({attempt}) with Codex account {account.Id}: pid={process?.Id.ToString() ?? "unknown"}; codexHome={RealCodexHome}; ideProfile={ideProfile}");
            return process != null;
        }
        catch (Exception ex)
        {
            Log($"Failed to start Antigravity ({attempt}) with profile for account {account.Id}: {ex.Message}");
            return false;
        }
    }

    private static bool LaunchAntigravityFromShell(string idePath,
                                                   AccountSnapshot account,
                                                   string ideProfile,
                                                   string attempt)
    {
        var info = new ProcessStartInfo
        {
            FileName = idePath,
            Arguments = $"--user-data-dir \"{ideProfile}\"",
            UseShellExecute = true,
            WorkingDirectory = Path.GetDirectoryName(idePath) ?? AppDirectory,
            WindowStyle = ProcessWindowStyle.Normal
        };

        try
        {
            var process = Process.Start(info);
            Log($"Started Antigravity ({attempt}) with Codex account {account.Id}: pid={process?.Id.ToString() ?? "unknown"}; codexHome={RealCodexHome}; ideProfile={ideProfile}");
            return process != null;
        }
        catch (Exception ex)
        {
            Log($"Failed to start Antigravity ({attempt}) with account {account.Id}: {ex.Message}");
            return false;
        }
    }

    private static bool LaunchIdeCommand(string idePath,
                                         AccountSnapshot account,
                                         string ideProfile,
                                         string command,
                                         string attempt)
    {
        var info = new ProcessStartInfo
        {
            FileName = idePath,
            UseShellExecute = false,
            WorkingDirectory = Path.GetDirectoryName(idePath) ?? AppDirectory,
            WindowStyle = ProcessWindowStyle.Hidden,
            CreateNoWindow = true
        };
        info.ArgumentList.Add("--user-data-dir");
        info.ArgumentList.Add(ideProfile);
        info.ArgumentList.Add("--command");
        info.ArgumentList.Add(command);
        info.Environment["CODEX_HOME"] = RealCodexHome;
        info.Environment["CODEX_SQLITE_HOME"] = RealCodexHome;

        try
        {
            var process = Process.Start(info);
            Log($"Started Antigravity command ({attempt}) for Codex account {account.Id}: pid={process?.Id.ToString() ?? "unknown"}; command={command}; ideProfile={ideProfile}");
            return process != null;
        }
        catch (Exception ex)
        {
            Log($"Failed to start Antigravity command ({attempt}) for account {account.Id}: {ex.Message}");
            return false;
        }
    }

    private static bool WaitForAntigravityMainWindowToOpen(string idePath,
                                                           TimeSpan timeout)
    {
        var deadline = DateTimeOffset.UtcNow.Add(timeout);
        while (DateTimeOffset.UtcNow < deadline)
        {
            var mainWindows = GetAntigravityProcesses()
                .Where(process => process.MainWindowHandle != IntPtr.Zero)
                .ToArray();
            if (mainWindows.Length > 0)
            {
                foreach (var process in mainWindows)
                {
                    Log($"Antigravity main window opened: pid={process.Id}");
                }

                DisposeProcesses(mainWindows);
                return true;
            }

            DisposeProcesses(mainWindows);
            Thread.Sleep(500);
        }

        return false;
    }

    private static bool MaterializeCodexAccount(AccountSnapshot targetAccount)
    {
        lock (AccountMaterializationRoot)
        {
            try
            {
                var targetStorage = GetStoredCodexHome(targetAccount);
                Directory.CreateDirectory(targetStorage);
                Directory.CreateDirectory(RealCodexHome);

                var currentAccountId = ReadMaterializedAccountId();
                var currentAuth = Path.Combine(RealCodexHome, "auth.json");
                if (!string.IsNullOrWhiteSpace(currentAccountId))
                {
                    var currentStorage = GetStoredCodexHome(currentAccountId);
                    var currentStoredAuth = Path.Combine(currentStorage, "auth.json");
                    if (File.Exists(currentAuth))
                    {
                        Directory.CreateDirectory(currentStorage);
                        CopyFileAtomically(currentAuth, currentStoredAuth);
                    }
                }

                var targetAuth = Path.Combine(targetStorage, "auth.json");
                if (!File.Exists(targetAuth))
                {
                    Log($"Codex account auth file is missing: {targetAccount.Id} ({targetAuth})");
                    return false;
                }

                CopyFileAtomically(targetAuth, currentAuth);
                WriteTextAtomically(MaterializedAccountPath, targetAccount.Id);

                RefreshAccountEmails();
                NotifyChanged();
                Log($"Codex account auth materialized: {targetAccount.Id} -> {currentAuth}");
                return true;
            }
            catch (Exception ex)
            {
                Log($"Failed to materialize Codex account {targetAccount.Id}: {ex.Message}");
                return false;
            }
        }
    }

    private static void CopyFileAtomically(string sourcePath, string destinationPath)
    {
        var temporaryPath = $"{destinationPath}.{Guid.NewGuid():N}.tmp";
        try
        {
            File.Copy(sourcePath, temporaryPath, overwrite: true);
            File.Move(temporaryPath, destinationPath, overwrite: true);
        }
        finally
        {
            if (File.Exists(temporaryPath))
            {
                File.Delete(temporaryPath);
            }
        }
    }

    private static void WriteTextAtomically(string destinationPath, string value)
    {
        var temporaryPath = $"{destinationPath}.{Guid.NewGuid():N}.tmp";
        try
        {
            File.WriteAllText(temporaryPath, value, Encoding.UTF8);
            File.Move(temporaryPath, destinationPath, overwrite: true);
        }
        finally
        {
            if (File.Exists(temporaryPath))
            {
                File.Delete(temporaryPath);
            }
        }
    }

    private static string ReadMaterializedAccountId()
    {
        try
        {
            if (File.Exists(MaterializedAccountPath))
            {
                var value = File.ReadAllText(MaterializedAccountPath, Encoding.UTF8)
                    .Trim();
                if (!string.IsNullOrWhiteSpace(value))
                {
                    return value;
                }
            }
        }
        catch (Exception ex)
        {
            Log($"Failed to read materialized Codex account marker: {ex.Message}");
        }

        return DefaultAccountId;
    }

    private static string GetStoredCodexHome(AccountSnapshot account)
    {
        var candidate = ExpandPath(account.CodexHome);
        if (string.Equals(
                Path.GetFullPath(candidate).TrimEnd(Path.DirectorySeparatorChar),
                Path.GetFullPath(RealCodexHome).TrimEnd(Path.DirectorySeparatorChar),
                StringComparison.OrdinalIgnoreCase))
        {
            return GetStoredCodexHome(account.Id);
        }

        return GetStoredCodexHome(account.Id, candidate);
    }

    private static string ResolveCodexHome(
        AccountSettings.Account account,
        string materializedAccountId)
    {
        if (string.Equals(materializedAccountId, account.Id,
                StringComparison.OrdinalIgnoreCase))
        {
            return RealCodexHome;
        }

        var storedCodexHome = GetStoredCodexHome(account.Id, account.CodexHome);
        if (Directory.Exists(storedCodexHome) ||
            File.Exists(Path.Combine(storedCodexHome, "auth.json")))
        {
            return storedCodexHome;
        }

        return ExpandPath(account.CodexHome);
    }

    private static string GetStoredCodexHome(string accountId, string? codexHome = null)
    {
        if (string.Equals(accountId, DefaultAccountId,
                StringComparison.OrdinalIgnoreCase))
        {
            return Path.Combine(AccountsDirectory, DefaultAccountId, "codex");
        }

        return ExpandPath(codexHome ??
                          Path.Combine(AccountsDirectory,
                              SanitizePathSegment(accountId), "codex"));
    }

    private static IEnumerable<string> GetKnownAntigravityExecutablePaths()
    {
        yield return Path.Combine(LocalAppData, "Programs", "Antigravity",
            "Antigravity.exe");
        yield return Path.Combine(LocalAppData, "Programs", "Antigravity IDE",
            "Antigravity IDE.exe");
    }

    private static void RefreshAccountEmails()
    {
        lock (SyncRoot)
        {
            var settings = ReadSettingsUnlocked();
            if (RefreshAccountEmailsUnlocked(settings))
            {
                WriteSettingsUnlocked(settings);
            }
        }
    }

    private static bool RefreshAccountEmailsUnlocked(AccountSettings settings)
    {
        var changed = false;
        foreach (var account in settings.Accounts)
        {
            var email = ReadAccountEmail(account) ?? "";
            if (!string.Equals(account.Email, email, StringComparison.Ordinal))
            {
                account.Email = email;
                changed = true;
            }
        }

        return changed;
    }

    private static string? ReadAccountEmail(AccountSettings.Account account)
    {
        var materializedAccountId = ReadMaterializedAccountId();
        if (string.Equals(materializedAccountId, account.Id,
                StringComparison.OrdinalIgnoreCase))
        {
            var materializedEmail = ReadCodexAuthEmail(
                Path.Combine(RealCodexHome, "auth.json"));
            if (!string.IsNullOrWhiteSpace(materializedEmail))
            {
                return materializedEmail;
            }
        }

        var storedEmail = ReadCodexAuthEmail(
            Path.Combine(GetStoredCodexHome(account.Id, account.CodexHome),
                "auth.json"));
        if (!string.IsNullOrWhiteSpace(storedEmail))
        {
            return storedEmail;
        }

        if (string.Equals(account.Id, DefaultAccountId,
                StringComparison.OrdinalIgnoreCase))
        {
            return ReadCodexAuthEmail(Path.Combine(RealCodexHome, "auth.json"));
        }

        return null;
    }

    private static string? ReadCodexAuthEmail(string authPath)
    {
        try
        {
            if (!File.Exists(authPath))
            {
                return null;
            }

            var node = JsonNode.Parse(File.ReadAllText(authPath, Encoding.UTF8));
            var idToken = node?["tokens"]?["id_token"]?.GetValue<string>();
            if (string.IsNullOrWhiteSpace(idToken))
            {
                return null;
            }

            var parts = idToken.Split('.');
            if (parts.Length < 2)
            {
                return null;
            }

            var payload = Encoding.UTF8.GetString(Base64UrlDecode(parts[1]));
            var payloadNode = JsonNode.Parse(payload);
            var email = payloadNode?["email"]?.GetValue<string>() ??
                        payloadNode?["preferred_username"]?.GetValue<string>();
            return string.IsNullOrWhiteSpace(email) ? null : email.Trim();
        }
        catch
        {
            return null;
        }
    }

    private static byte[] Base64UrlDecode(string value)
    {
        var base64 = value.Replace('-', '+').Replace('_', '/');
        var padding = base64.Length % 4;
        if (padding > 0)
        {
            base64 = base64.PadRight(base64.Length + 4 - padding, '=');
        }

        return Convert.FromBase64String(base64);
    }

    private static string GetIdeProfilePath(AccountSnapshot account)
    {
        if (string.Equals(account.Id, DefaultAccountId, StringComparison.OrdinalIgnoreCase))
        {
            return GetDefaultAntigravityProfilePath();
        }

        return Path.Combine(IdeProfilesDirectory, SanitizePathSegment(account.Id));
    }

    private static string GetDefaultAntigravityProfilePath()
    {
        var appData = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
        return Path.Combine(appData, "Antigravity IDE");
    }

    private static void EnsureReloadKeybindingsForKnownProfiles()
    {
        foreach (var target in SupportedIdeTargets)
        {
            EnsureIdeReloadKeybinding(target.DefaultProfilePath);
        }

        try
        {
            if (!Directory.Exists(IdeProfilesDirectory))
            {
                return;
            }

            foreach (var profile in Directory.EnumerateDirectories(IdeProfilesDirectory))
            {
                EnsureIdeReloadKeybinding(profile);
            }
        }
        catch (Exception ex)
        {
            Log($"Failed to update Antigravity reload keybindings for known profiles: {ex.Message}");
        }
    }

    private static void EnsureIdeReloadKeybinding(string ideProfile)
    {
        try
        {
            var userDirectory = Path.Combine(ideProfile, "User");
            Directory.CreateDirectory(userDirectory);

            var keybindingsPath = Path.Combine(userDirectory, "keybindings.json");
            const string key = "ctrl+alt+shift+r";
            const string command = "workbench.action.reloadWindow";
            var entry =
                $"    {{{Environment.NewLine}" +
                $"        \"key\": \"{key}\",{Environment.NewLine}" +
                $"        \"command\": \"{command}\"{Environment.NewLine}" +
                "    }";

            if (!File.Exists(keybindingsPath))
            {
                File.WriteAllText(keybindingsPath,
                    $"[{Environment.NewLine}{entry}{Environment.NewLine}]{Environment.NewLine}",
                    Encoding.UTF8);
                Log($"Created IDE reload keybinding: {keybindingsPath}");
                return;
            }

            var text = File.ReadAllText(keybindingsPath, Encoding.UTF8);
            var escapedKey = Regex.Escape(key);
            var escapedCommand = Regex.Escape(command);
            var existingKeyThenCommand =
                $"\\{{[^{{}}]*\"key\"\\s*:\\s*\"{escapedKey}\"[^{{}}]*\"command\"\\s*:\\s*\"{escapedCommand}\"[^{{}}]*\\}}";
            var existingCommandThenKey =
                $"\\{{[^{{}}]*\"command\"\\s*:\\s*\"{escapedCommand}\"[^{{}}]*\"key\"\\s*:\\s*\"{escapedKey}\"[^{{}}]*\\}}";
            if (Regex.IsMatch(text, existingKeyThenCommand,
                    RegexOptions.IgnoreCase | RegexOptions.Singleline) ||
                Regex.IsMatch(text, existingCommandThenKey,
                    RegexOptions.IgnoreCase | RegexOptions.Singleline))
            {
                return;
            }

            var openIndex = text.IndexOf('[');
            var closeIndex = text.LastIndexOf(']');
            if (openIndex < 0 || closeIndex < openIndex)
            {
                File.Copy(keybindingsPath, $"{keybindingsPath}.bak-taskbarstats",
                    overwrite: true);
                File.WriteAllText(keybindingsPath,
                    $"[{Environment.NewLine}{entry}{Environment.NewLine}]{Environment.NewLine}",
                    Encoding.UTF8);
                Log($"Reset malformed IDE keybindings file and added reload shortcut: {keybindingsPath}");
                return;
            }

            var inner = text.Substring(openIndex + 1, closeIndex - openIndex - 1);
            var innerWithoutComments = string.Join(Environment.NewLine,
                inner.Split(["\r\n", "\n"], StringSplitOptions.None)
                    .Where(line => !line.TrimStart().StartsWith("//",
                        StringComparison.Ordinal)));
            var comma = string.IsNullOrWhiteSpace(innerWithoutComments) ? "" : ",";
            var updated =
                text[..closeIndex].TrimEnd() +
                comma +
                Environment.NewLine +
                entry +
                Environment.NewLine +
                text[closeIndex..];
            File.WriteAllText(keybindingsPath, updated, Encoding.UTF8);
            Log($"Added IDE reload keybinding: {keybindingsPath}");
        }
        catch (Exception ex)
        {
            Log($"Failed to ensure IDE reload keybinding in {ideProfile}: {ex.Message}");
        }
    }

    private static bool SendReloadShortcutToIdeWindow(
        int processId,
        AccountSnapshot account,
        string ideDisplayName)
    {
        var script = string.Join(Environment.NewLine, new[]
        {
            "$ErrorActionPreference = \"Stop\"",
            "$shell = New-Object -ComObject WScript.Shell",
            $"if (-not $shell.AppActivate({processId})) {{",
            $"    throw \"{ideDisplayName} window could not be activated.\"",
            "}",
            "Start-Sleep -Milliseconds 300",
            "$shell.SendKeys(\"^%+r\")"
        });
        var encodedScript = Convert.ToBase64String(Encoding.Unicode.GetBytes(script));

        var info = new ProcessStartInfo
        {
            FileName = "powershell.exe",
            UseShellExecute = false,
            CreateNoWindow = true,
            WindowStyle = ProcessWindowStyle.Hidden,
            RedirectStandardOutput = true,
            RedirectStandardError = true
        };
        info.ArgumentList.Add("-NoProfile");
        info.ArgumentList.Add("-ExecutionPolicy");
        info.ArgumentList.Add("Bypass");
        info.ArgumentList.Add("-EncodedCommand");
        info.ArgumentList.Add(encodedScript);

        try
        {
            using var process = Process.Start(info);
            if (process is null)
            {
                Log($"Failed to start {ideDisplayName} reload shortcut sender for account {account.Id}");
                return false;
            }

            if (!process.WaitForExit(8000))
            {
                process.Kill(entireProcessTree: true);
                Log($"{ideDisplayName} reload shortcut sender timed out for account {account.Id}");
                return false;
            }

            if (process.ExitCode == 0)
            {
                return true;
            }

            var error = process.StandardError.ReadToEnd().Trim();
            var output = process.StandardOutput.ReadToEnd().Trim();
            Log($"{ideDisplayName} reload shortcut sender failed for account {account.Id}: exit={process.ExitCode}; error={error}; output={output}");
            return false;
        }
        catch (Exception ex)
        {
            Log($"{ideDisplayName} reload shortcut sender failed for account {account.Id}: {ex.Message}");
            return false;
        }
    }

    private static void DeleteDirectoryBestEffort(string path)
    {
        try
        {
            if (Directory.Exists(path))
            {
                Directory.Delete(path, recursive: true);
            }
        }
        catch (Exception ex)
        {
            Log($"Failed to delete directory {path}: {ex.Message}");
        }
    }

    private static void NotifyChanged()
    {
        Interlocked.Increment(ref s_changeVersion);
    }

    private static string SanitizePathSegment(string value)
    {
        var invalid = Path.GetInvalidFileNameChars();
        var chars = value.Select(ch => invalid.Contains(ch) ? '_' : ch).ToArray();
        var sanitized = new string(chars).Trim();
        return string.IsNullOrWhiteSpace(sanitized) ? "account" : sanitized;
    }

    private static AccountSettings ReadSettingsUnlocked()
    {
        if (!File.Exists(SettingsPath))
        {
            return new AccountSettings
            {
                ActiveAccountId = DefaultAccountId,
                Accounts = [CreateDefaultAccount()]
            };
        }

        try
        {
            var settings = JsonSerializer.Deserialize<AccountSettings>(
                File.ReadAllText(SettingsPath, Encoding.UTF8),
                CreateJsonOptions());
            return settings ?? new AccountSettings();
        }
        catch (Exception ex)
        {
            Log($"Settings file was reset because it could not be parsed: {ex.Message}");
            return new AccountSettings
            {
                ActiveAccountId = DefaultAccountId,
                Accounts = [CreateDefaultAccount()]
            };
        }
    }

    private static void WriteSettingsUnlocked(AccountSettings settings)
    {
        var temp = $"{SettingsPath}.tmp";
        var json = JsonSerializer.Serialize(settings, CreateJsonOptions());
        File.WriteAllText(temp, json, Encoding.UTF8);
        File.Move(temp, SettingsPath, overwrite: true);
    }

    private static AccountSettings.Account CreateDefaultAccount() => new()
    {
        Id = DefaultAccountId,
        Label = "Default",
        CodexHome = Path.Combine(UserProfile, ".codex")
    };

    private static string ExpandPath(string path) =>
        Environment.ExpandEnvironmentVariables(path);

    private static JsonSerializerOptions CreateJsonOptions() => new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        WriteIndented = true
    };

    private static void Log(string message)
    {
        try
        {
            Directory.CreateDirectory(LogsDirectory);
            File.AppendAllText(
                LogPath,
                $"{DateTimeOffset.Now:O} [loader] {message}{Environment.NewLine}");
        }
        catch
        {
            // Logging must never break account handling.
        }
    }

    private sealed class AccountSettings
    {
        public string ActiveAccountId { get; set; } = DefaultAccountId;
        public List<Account> Accounts { get; set; } = [];

        public sealed class Account
        {
            public string Id { get; set; } = "";
            public string Label { get; set; } = "";
            public string Email { get; set; } = "";
            public string CodexHome { get; set; } = "";
            public string RateLimitText { get; set; } = "";
            public bool AutoStartRateLimitWindow { get; set; }
            public long AutoStartScheduledResetAtUnix { get; set; }
            public long AutoStartLastAttemptedResetAtUnix { get; set; }
            public long AutoStartLastSucceededResetAtUnix { get; set; }
            public long AutoStartLastEmptyWindowAttemptAtUnix { get; set; }
        }
    }
}

internal sealed record AccountSnapshot(
    string Id,
    string Label,
    string CodexHome,
    bool AutoStartRateLimitWindow = false,
    long AutoStartScheduledResetAtUnix = 0,
    long AutoStartLastAttemptedResetAtUnix = 0,
    long AutoStartLastEmptyWindowAttemptAtUnix = 0);

internal sealed record IdeTarget(
    string Id,
    string DisplayName,
    string[] ProcessNames,
    string DefaultProfilePath);

internal sealed record RunningIdeWindow(
    IdeTarget Target,
    int ProcessId,
    string Title);
