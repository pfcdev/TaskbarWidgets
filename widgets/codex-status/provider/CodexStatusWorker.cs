using System.Diagnostics;
using System.Text;
using System.Text.Json.Nodes;
using TaskbarWidgets.Loader.Core;

namespace TaskbarWidgets.Loader;

internal static class CodexStatusWorker
{
    private static readonly object RateLimitRetryGate = new();
    private static readonly Dictionary<string, RateLimitRetryState> RateLimitRetryStates =
        new(StringComparer.OrdinalIgnoreCase);

    public static async Task RunAsync(string[] args, CancellationToken cancellationToken)
    {
        var once = args.Any(arg => string.Equals(arg, "--once", StringComparison.OrdinalIgnoreCase));
        var rateLimitInterval = GetInterval(args);
        var stateInterval = once ? TimeSpan.Zero : TimeSpan.FromSeconds(2);
        var nextRateLimitRefresh = DateTimeOffset.MinValue;
        string? observedAccountId = null;
        long observedAccountChangeVersion = -1;

        Directory.CreateDirectory(GetStatusDirectory());
        await using var appServers = new CodexAppServerPool(FindCodexExecutable, Log);

        do
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (!ProviderActivation.IsEnabled("codex-status"))
            {
                await appServers.StopAllAsync();
                await Task.Delay(TimeSpan.FromSeconds(5), cancellationToken);
                continue;
            }
            var accountChangeVersion = AccountManager.GetChangeVersion();
            var activeAccount = AccountManager.GetActiveAccount();
            var accounts = AccountManager.GetAccounts();
            await appServers.ReconcileAsync(
                accounts.Select(ToAppServerAccount),
                cancellationToken);
            var refreshRateLimits = once ||
                                    DateTimeOffset.UtcNow >= nextRateLimitRefresh ||
                                    observedAccountChangeVersion != accountChangeVersion ||
                                    !string.Equals(observedAccountId, activeAccount.Id,
                                        StringComparison.OrdinalIgnoreCase);
            var status = await CollectStatusAsync(
                activeAccount,
                refreshRateLimits,
                appServers,
                cancellationToken);
            WriteStatus(status);
            if (refreshRateLimits)
            {
                observedAccountId = activeAccount.Id;
                observedAccountChangeVersion = accountChangeVersion;
                nextRateLimitRefresh = DateTimeOffset.UtcNow.Add(rateLimitInterval);
                if (await RefreshAccountRateLimitSummariesAsync(
                        status,
                        accounts,
                        appServers,
                        cancellationToken))
                {
                    // Confirm the new rolling-window timestamp promptly after
                    // the synthetic message succeeds.
                    nextRateLimitRefresh = DateTimeOffset.MinValue;
                }
            }

            if (!once)
            {
                await DelayUntilNextIntervalOrAccountChangeAsync(
                    stateInterval,
                    accountChangeVersion,
                    cancellationToken);
            }
        }
        while (!once && !cancellationToken.IsCancellationRequested);
    }

    private static async Task DelayUntilNextIntervalOrAccountChangeAsync(
        TimeSpan interval,
        long observedAccountChangeVersion,
        CancellationToken cancellationToken)
    {
        var deadline = DateTimeOffset.UtcNow.Add(interval);
        while (DateTimeOffset.UtcNow < deadline)
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (AccountManager.GetChangeVersion() != observedAccountChangeVersion)
            {
                return;
            }

            var remaining = deadline - DateTimeOffset.UtcNow;
            var delay = remaining < TimeSpan.FromSeconds(1)
                ? remaining
                : TimeSpan.FromSeconds(1);
            if (delay > TimeSpan.Zero)
            {
                await Task.Delay(delay, cancellationToken);
            }
        }
    }
static TimeSpan GetInterval(string[] args)
{
    for (var i = 0; i < args.Length - 1; i++)
    {
        if (string.Equals(args[i], "--interval", StringComparison.OrdinalIgnoreCase) &&
            int.TryParse(args[i + 1], out var seconds) &&
            seconds >= 5)
        {
            return TimeSpan.FromSeconds(seconds);
        }
    }

    return TimeSpan.FromSeconds(60);
}

static async Task<CodexStatus> CollectStatusAsync(
    AccountSnapshot activeAccount,
    bool refreshRateLimits,
    CodexAppServerPool appServers,
    CancellationToken cancellationToken)
{
    var status = new CodexStatus
    {
        Version = 1,
        UpdatedAtUnix = DateTimeOffset.UtcNow.ToUnixTimeSeconds(),
        Status = "ok",
        ActiveAccountId = activeAccount.Id,
        ActiveAccountLabel = activeAccount.Label
    };

    if (refreshRateLimits)
    {
        try
        {
            var appServer = await ReadRateLimitsWithBackoffAsync(
                appServers,
                activeAccount,
                cancellationToken);
            status.PlanType = appServer.PlanType;
            status.PrimaryUsedPercent = appServer.PrimaryUsedPercent;
            status.PrimaryWindowMins = appServer.PrimaryWindowMins;
            status.PrimaryResetsAtUnix = appServer.PrimaryResetsAtUnix;
            status.SecondaryUsedPercent = appServer.SecondaryUsedPercent;
            status.SecondaryWindowMins = appServer.SecondaryWindowMins;
            status.SecondaryResetsAtUnix = appServer.SecondaryResetsAtUnix;
            status.CreditsBalance = appServer.CreditsBalance;
            status.CreditsUnlimited = appServer.CreditsUnlimited;
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            throw;
        }
        catch (Exception ex)
        {
            status.Status = "degraded";
            status.Error = $"rate-limits: {ex.Message}";
            PreservePreviousRateLimitFields(status);
        }

        try
        {
            var usage = ReadLocalUsage30d(activeAccount.CodexHome);
            status.Tokens30d = usage.Tokens;
            status.ThreadCount30d = usage.Threads;
        }
        catch (Exception ex)
        {
            status.Status = "degraded";
            status.Error = string.IsNullOrWhiteSpace(status.Error)
                ? $"usage-30d: {ex.Message}"
                : $"{status.Error}; usage-30d: {ex.Message}";
        }
    }
    else
    {
        PreservePreviousRateLimitFields(status);
    }

    try
    {
        var task = CodexSessionStateReader.ReadLatest(activeAccount.CodexHome);
        status.TaskState = task.State;
        status.TaskLabel = task.Label;
        status.TaskTitle = task.Title;
        status.TaskSource = task.Source;
        status.TaskProject = task.Project;
        status.TaskUpdatedAtUnix = task.UpdatedAtUnix;
    }
    catch (Exception ex)
    {
        status.Status = "degraded";
        status.Error = string.IsNullOrWhiteSpace(status.Error)
            ? $"task-state: {ex.Message}"
            : $"{status.Error}; task-state: {ex.Message}";
    }

    return status;
}

static async Task<bool> RefreshAccountRateLimitSummariesAsync(
    CodexStatus activeStatus,
    IReadOnlyList<AccountSnapshot> accounts,
    CodexAppServerPool appServers,
    CancellationToken cancellationToken)
{
    var autoStartSucceeded = false;
    foreach (var account in accounts)
    {
        cancellationToken.ThrowIfCancellationRequested();

        var summary = "-- -- -- --";
        double? observedPrimaryUsedPercent = null;
        long? observedPrimaryWindowMins = null;
        long? observedPrimaryResetAtUnix = null;
        if (string.Equals(account.Id, activeStatus.ActiveAccountId,
                StringComparison.OrdinalIgnoreCase))
        {
            observedPrimaryUsedPercent = activeStatus.PrimaryUsedPercent;
            observedPrimaryWindowMins = activeStatus.PrimaryWindowMins;
            observedPrimaryResetAtUnix = activeStatus.PrimaryResetsAtUnix;
            summary = FormatRateLimitSummary(
                activeStatus.PrimaryUsedPercent,
                activeStatus.PrimaryResetsAtUnix,
                activeStatus.SecondaryUsedPercent,
                activeStatus.Tokens30d);
        }
        else
        {
            try
            {
                var appServer = await ReadRateLimitsWithBackoffAsync(
                    appServers,
                    account,
                    cancellationToken);
                observedPrimaryUsedPercent = appServer.PrimaryUsedPercent;
                observedPrimaryWindowMins = appServer.PrimaryWindowMins;
                observedPrimaryResetAtUnix = appServer.PrimaryResetsAtUnix;
                var usage = ReadLocalUsage30d(account.CodexHome);
                summary = FormatRateLimitSummary(
                    appServer.PrimaryUsedPercent,
                    appServer.PrimaryResetsAtUnix,
                    appServer.SecondaryUsedPercent,
                    usage.Tokens);
            }
            catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
            {
                throw;
            }
            catch
            {
                // Keep the menu readable even when a side account is logged out
                // or Codex cannot provide rate limits for that profile.
            }
        }

        AccountManager.SetAccountRateLimitText(account.Id, summary);
        AccountManager.ObserveAutoStartRateLimitWindow(
            account.Id,
            observedPrimaryResetAtUnix);

        var nowUnix = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        var scheduledResetAtUnix = CodexRateLimitAutoStartPolicy.SelectSchedule(
            account.AutoStartScheduledResetAtUnix,
            account.AutoStartLastAttemptedResetAtUnix,
            observedPrimaryResetAtUnix ?? 0,
            nowUnix);
        var taskState = string.Equals(account.Id, activeStatus.ActiveAccountId,
                StringComparison.OrdinalIgnoreCase)
            ? activeStatus.TaskState
            : CodexSessionStateReader.ReadLatest(account.CodexHome).State;
        var emptyWindowDecision = CodexRateLimitAutoStartPolicy.EvaluateEmptyWindow(
            account.AutoStartRateLimitWindow,
            observedPrimaryUsedPercent,
            observedPrimaryWindowMins,
            observedPrimaryResetAtUnix,
            account.AutoStartLastEmptyWindowAttemptAtUnix,
            nowUnix,
            taskState);
        if (emptyWindowDecision == CodexRateLimitAutoStartDecision.Due &&
            AccountManager.TryClaimAutoStartEmptyWindow(
                account.Id,
                account.AutoStartLastEmptyWindowAttemptAtUnix,
                nowUnix))
        {
            autoStartSucceeded |= await SendAutoStartMessageAsync(
                appServers,
                account,
                observedPrimaryResetAtUnix ?? nowUnix,
                cancellationToken);
            continue;
        }

        var decision = CodexRateLimitAutoStartPolicy.Evaluate(
            account.AutoStartRateLimitWindow,
            scheduledResetAtUnix,
            account.AutoStartLastAttemptedResetAtUnix,
            nowUnix,
            taskState);
        if (decision == CodexRateLimitAutoStartDecision.Due &&
            AccountManager.TryClaimAutoStartRateLimitWindow(
                account.Id,
                scheduledResetAtUnix))
        {
            autoStartSucceeded |= await SendAutoStartMessageAsync(
                appServers,
                account,
                scheduledResetAtUnix,
                cancellationToken);
        }
    }

    return autoStartSucceeded;
}

static async Task<bool> SendAutoStartMessageAsync(
    CodexAppServerPool appServers,
    AccountSnapshot account,
    long resetAtUnix,
    CancellationToken cancellationToken)
{
    var stdout = "";
    try
    {
        Directory.CreateDirectory(AppPaths.RuntimeDirectory);
        stdout = await appServers.RunAutoStartMessageAsync(
            ToAppServerAccount(account),
            AppPaths.RuntimeDirectory,
            cancellationToken);
        if (!HasExpectedAutoStartResponse(stdout))
        {
            throw new InvalidOperationException(
                "Codex auto-start did not return the expected OK response");
        }

        AccountManager.MarkAutoStartRateLimitWindowSucceeded(account.Id, resetAtUnix);
        AccountManager.ReportAutoStartRateLimitWindowResult(
            account.Id,
            resetAtUnix,
            success: true,
            null);
        return true;
    }
    catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
    {
        throw;
    }
    catch (Exception ex)
    {
        AccountManager.ReportAutoStartRateLimitWindowResult(
            account.Id,
            resetAtUnix,
            success: false,
            ex.Message);
        return false;
    }
    finally
    {
        AccountManager.ReportAutoStartRateLimitWindowOutput(
            account.Id,
            resetAtUnix,
            stdout,
            "");
    }
}

static string FormatRateLimitSummary(double? primaryUsedPercent,
                                     long? primaryResetsAtUnix,
                                     double? secondaryUsedPercent,
                                     long tokens30d) =>
    $"{FormatRemainingPercent(primaryUsedPercent)} " +
    $"{FormatReset(primaryResetsAtUnix)} " +
    $"{FormatRemainingPercent(secondaryUsedPercent)} " +
    $"{FormatTokenCount(tokens30d)}";

static string FormatRemainingPercent(double? usedPercent)
{
    if (usedPercent is null)
    {
        return "--";
    }

    var remaining = Math.Clamp(100.0 - usedPercent.Value, 0.0, 100.0);
    return $"{remaining:0}%";
}

static string FormatReset(long? unixTime)
{
    if (unixTime is null || unixTime <= 0)
    {
        return "--";
    }

    var seconds = unixTime.Value - DateTimeOffset.UtcNow.ToUnixTimeSeconds();
    if (seconds <= 0)
    {
        return "NOW";
    }

    var minutes = (seconds + 59) / 60;
    if (minutes < 60)
    {
        return $"{minutes}M";
    }

    if (minutes < 60 * 24)
    {
        return $"{(minutes + 59) / 60}H";
    }

    return $"{(minutes + 60 * 24 - 1) / (60 * 24)}D";
}

static string FormatTokenCount(long value)
{
    if (value >= 1_000_000_000)
    {
        return $"{value / 1_000_000_000.0:0.0}B";
    }

    if (value >= 1_000_000)
    {
        return $"{value / 1_000_000.0:0}M";
    }

    if (value >= 1_000)
    {
        return $"{value / 1_000.0:0}K";
    }

    return value.ToString();
}

static void PreservePreviousRateLimitFields(CodexStatus status)
{
    try
    {
        var path = GetStatusPath();
        if (!File.Exists(path))
        {
            return;
        }

        var previous = new WidgetStateStore().ReadData<CodexStatus>("codex-status");
        if (previous is null)
        {
            return;
        }

        status.PlanType ??= previous.PlanType;
        status.PrimaryUsedPercent ??= previous.PrimaryUsedPercent;
        status.PrimaryWindowMins ??= previous.PrimaryWindowMins;
        status.PrimaryResetsAtUnix ??= previous.PrimaryResetsAtUnix;
        status.SecondaryUsedPercent ??= previous.SecondaryUsedPercent;
        status.SecondaryWindowMins ??= previous.SecondaryWindowMins;
        status.SecondaryResetsAtUnix ??= previous.SecondaryResetsAtUnix;
        status.CreditsBalance ??= previous.CreditsBalance;
        status.CreditsUnlimited ??= previous.CreditsUnlimited;
        status.Tokens30d = previous.Tokens30d;
        status.ThreadCount30d = previous.ThreadCount30d;
    }
    catch
    {
        // Best effort. A broken previous file must not block fresh status data.
    }
}

static async Task<AppServerStatus> ReadRateLimitsWithBackoffAsync(
    CodexAppServerPool appServers,
    AccountSnapshot account,
    CancellationToken cancellationToken)
{
    var codexHome = account.CodexHome;
    var now = DateTimeOffset.UtcNow;
    lock (RateLimitRetryGate)
    {
        if (RateLimitRetryStates.TryGetValue(codexHome, out var retry) &&
            retry.RetryAt > now)
        {
            var seconds = Math.Max(1, (int)Math.Ceiling((retry.RetryAt - now).TotalSeconds));
            throw new InvalidOperationException(
                $"Codex rate-limit refresh is backing off for {seconds}s after repeated failures.");
        }
    }

    try
    {
        var limits = await appServers.ReadRateLimitsAsync(
            ToAppServerAccount(account),
            cancellationToken);
        var snapshot = limits["rateLimitsByLimitId"]?["codex"] ?? limits["rateLimits"];
        if (snapshot is null)
        {
            throw new InvalidOperationException("Codex rate limit snapshot was empty");
        }

        var result = new AppServerStatus
        {
            PlanType = snapshot["planType"]?.GetValue<string>(),
            PrimaryUsedPercent = snapshot["primary"]?["usedPercent"]?.GetValue<double>(),
            PrimaryWindowMins = snapshot["primary"]?["windowDurationMins"]?.GetValue<long?>(),
            PrimaryResetsAtUnix = snapshot["primary"]?["resetsAt"]?.GetValue<long?>(),
            SecondaryUsedPercent = snapshot["secondary"]?["usedPercent"]?.GetValue<double>(),
            SecondaryWindowMins = snapshot["secondary"]?["windowDurationMins"]?.GetValue<long?>(),
            SecondaryResetsAtUnix = snapshot["secondary"]?["resetsAt"]?.GetValue<long?>(),
            CreditsBalance = snapshot["credits"]?["balance"]?.GetValue<string>(),
            CreditsUnlimited = snapshot["credits"]?["unlimited"]?.GetValue<bool?>()
        };
        lock (RateLimitRetryGate)
        {
            RateLimitRetryStates.Remove(codexHome);
        }
        return result;
    }
    catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
    {
        throw;
    }
    catch
    {
        lock (RateLimitRetryGate)
        {
            var failures = RateLimitRetryStates.TryGetValue(codexHome, out var previous)
                ? Math.Min(previous.Failures + 1, 8)
                : 1;
            var delaySeconds = Math.Min(300, 15 * (1 << Math.Min(failures - 1, 5)));
            RateLimitRetryStates[codexHome] = new RateLimitRetryState(
                failures,
                DateTimeOffset.UtcNow.AddSeconds(delaySeconds));
        }
        throw;
    }
}

static CodexProcessCommand FindCodexExecutable()
{
    var appData = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
    var native = Path.Combine(appData, "npm", "node_modules", "@openai", "codex",
        "node_modules", "@openai", "codex-win32-x64", "vendor",
        "x86_64-pc-windows-msvc", "codex", "codex.exe");
    if (File.Exists(native))
    {
        return new CodexProcessCommand(native, []);
    }

    var bundled = FindIdeBundledCodexExecutable();
    if (!string.IsNullOrWhiteSpace(bundled))
    {
        return new CodexProcessCommand(bundled, []);
    }

    var npmCodexPs1 = Path.Combine(appData, "npm", "codex.ps1");
    if (File.Exists(npmCodexPs1))
    {
        return new CodexProcessCommand("pwsh", ["-NoProfile", "-ExecutionPolicy", "Bypass", "-File", npmCodexPs1]);
    }

    return new CodexProcessCommand("codex", []);
}

static string? FindIdeBundledCodexExecutable()
{
    var userProfile = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
    var extensionRoots = new[]
    {
        Path.Combine(userProfile, ".vscode", "extensions"),
        Path.Combine(userProfile, ".vscode-insiders", "extensions"),
        Path.Combine(userProfile, ".antigravity", "extensions")
    };

    foreach (var root in extensionRoots)
    {
        try
        {
            if (!Directory.Exists(root))
            {
                continue;
            }

            foreach (var extension in Directory
                         .EnumerateDirectories(root, "openai.chatgpt-*")
                         .OrderByDescending(Directory.GetLastWriteTimeUtc))
            {
                var candidate = Path.Combine(
                    extension, "bin", "windows-x86_64", "codex.exe");
                if (File.Exists(candidate))
                {
                    return candidate;
                }
            }
        }
        catch (IOException)
        {
            // A concurrently updating IDE extension is skipped.
        }
        catch (UnauthorizedAccessException)
        {
            // Continue to the next IDE root or the CLI fallback.
        }
    }

    return null;
}

static Usage30d ReadLocalUsage30d(string codexHome)
{
    var stateDb = Path.Combine(codexHome, "state_5.sqlite");
    if (!File.Exists(stateDb))
    {
        return new Usage30d(0, 0);
    }

    var sqlite = FindSqliteExecutable();
    if (sqlite is null)
    {
        return new Usage30d(0, 0);
    }

    const string query = """
        select coalesce(sum(tokens_used), 0) || '|' || count(*)
        from threads
        where updated_at >= unixepoch('now', '-30 days');
        """;

    using var process = new Process();
    process.StartInfo = new ProcessStartInfo
    {
        FileName = sqlite,
        RedirectStandardOutput = true,
        RedirectStandardError = true,
        UseShellExecute = false,
        CreateNoWindow = true,
        StandardOutputEncoding = Encoding.UTF8,
        StandardErrorEncoding = Encoding.UTF8
    };
    process.StartInfo.ArgumentList.Add(stateDb);
    process.StartInfo.ArgumentList.Add(query);

    process.Start();
    var output = process.StandardOutput.ReadToEnd();
    process.WaitForExit(5000);
    if (!process.HasExited)
    {
        TryKill(process);
        return new Usage30d(0, 0);
    }

    var parts = output.Trim().Split('|');
    if (parts.Length != 2 ||
        !long.TryParse(parts[0], out var tokens) ||
        !long.TryParse(parts[1], out var threads))
    {
        return new Usage30d(0, 0);
    }

    return new Usage30d(tokens, threads);
}

static string? FindSqliteExecutable()
{
    var path = Environment.GetEnvironmentVariable("PATH") ?? "";
    foreach (var dir in path.Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries))
    {
        var candidate = Path.Combine(dir.Trim(), "sqlite3.exe");
        if (File.Exists(candidate))
        {
            return candidate;
        }
    }

    var userProfile = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
    var androidSdk = Path.Combine(userProfile, "AppData", "Local", "Android",
        "Sdk", "platform-tools", "sqlite3.exe");
    return File.Exists(androidSdk) ? androidSdk : null;
}

static void WriteStatus(CodexStatus status)
{
    new WidgetStateStore().Write("codex-status", status,
        string.Equals(status.Status, "ok", StringComparison.OrdinalIgnoreCase) ? "ok" : "error",
        status.Error);
}

static string GetStatusDirectory()
{
    return AppPaths.AppDirectory;
}

static string GetStatusPath() => WidgetStateStore.PathFor("codex-status");

static CodexAppServerAccount ToAppServerAccount(AccountSnapshot account) =>
    new(account.Id, account.CodexHome);

static void Log(string message)
{
    try
    {
        Directory.CreateDirectory(AppPaths.LogsDirectory);
        File.AppendAllText(
            Path.Combine(AppPaths.LogsDirectory, "loader.log"),
            $"{DateTimeOffset.Now:O} [codex-status] {message}{Environment.NewLine}");
    }
    catch
    {
        // Diagnostics must never interrupt widget updates.
    }
}

static bool HasExpectedAutoStartResponse(string stdout)
{
    var lastLine = stdout
        .Split(['\r', '\n'], StringSplitOptions.RemoveEmptyEntries |
                              StringSplitOptions.TrimEntries)
        .LastOrDefault();
    return string.Equals(lastLine, "OK", StringComparison.OrdinalIgnoreCase);
}

static void TryKill(Process process)
{
    try
    {
        if (!process.HasExited)
        {
            process.Kill(entireProcessTree: true);
        }
    }
    catch
    {
        // Best effort.
    }
}

internal sealed record RateLimitRetryState(int Failures, DateTimeOffset RetryAt);
internal sealed record Usage30d(long Tokens, long Threads);
internal sealed class AppServerStatus
{
    public string? PlanType { get; init; }
    public double? PrimaryUsedPercent { get; init; }
    public long? PrimaryWindowMins { get; init; }
    public long? PrimaryResetsAtUnix { get; init; }
    public double? SecondaryUsedPercent { get; init; }
    public long? SecondaryWindowMins { get; init; }
    public long? SecondaryResetsAtUnix { get; init; }
    public string? CreditsBalance { get; init; }
    public bool? CreditsUnlimited { get; init; }
}

internal sealed class CodexStatus
{
    public int Version { get; init; }
    public long UpdatedAtUnix { get; init; }
    public string Status { get; set; } = "ok";
    public string? Error { get; set; }
    public string? ActiveAccountId { get; set; }
    public string? ActiveAccountLabel { get; set; }
    public string? PlanType { get; set; }
    public double? PrimaryUsedPercent { get; set; }
    public long? PrimaryWindowMins { get; set; }
    public long? PrimaryResetsAtUnix { get; set; }
    public double? SecondaryUsedPercent { get; set; }
    public long? SecondaryWindowMins { get; set; }
    public long? SecondaryResetsAtUnix { get; set; }
    public string? CreditsBalance { get; set; }
    public bool? CreditsUnlimited { get; set; }
    public long Tokens30d { get; set; }
    public long ThreadCount30d { get; set; }
    public string TaskState { get; set; } = "IDLE";
    public string TaskLabel { get; set; } = "IDLE";
    public string? TaskTitle { get; set; }
    public string TaskSource { get; set; } = "Codex";
    public string? TaskProject { get; set; }
    public long TaskUpdatedAtUnix { get; set; }
}

}

