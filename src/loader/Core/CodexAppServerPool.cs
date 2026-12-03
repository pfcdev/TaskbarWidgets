using System.Collections.Concurrent;
using System.Diagnostics;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace TaskbarWidgets.Loader.Core;

internal sealed record CodexProcessCommand(string Path, string[] Arguments);

internal sealed record CodexAppServerAccount(string Id, string CodexHome);

internal sealed class CodexAppServerPool : IAsyncDisposable
{
    private readonly Func<CodexProcessCommand> _commandFactory;
    private readonly Action<string> _log;
    private readonly Dictionary<string, CodexAppServerSession> _sessions =
        new(StringComparer.OrdinalIgnoreCase);
    private readonly SemaphoreSlim _operationGate = new(1, 1);
    private readonly SemaphoreSlim _gate = new(1, 1);
    private bool _disposed;

    public CodexAppServerPool(
        Func<CodexProcessCommand> commandFactory,
        Action<string>? log = null)
    {
        _commandFactory = commandFactory;
        _log = log ?? (_ => { });
    }

    internal int SessionCount => _sessions.Count;

    internal int StartedProcessCount => _sessions.Values.Count(session => session.ProcessId is not null);

    internal int? GetProcessId(string accountId) =>
        _sessions.TryGetValue(accountId, out var session) ? session.ProcessId : null;

    public async Task ReconcileAsync(
        IEnumerable<CodexAppServerAccount> accounts,
        CancellationToken cancellationToken)
    {
        var desired = accounts
            .Where(account => !string.IsNullOrWhiteSpace(account.Id) &&
                              !string.IsNullOrWhiteSpace(account.CodexHome))
            .GroupBy(account => account.Id, StringComparer.OrdinalIgnoreCase)
            .Select(group => group.First())
            .ToDictionary(account => account.Id, StringComparer.OrdinalIgnoreCase);

        await _operationGate.WaitAsync(cancellationToken);
        try
        {
            await _gate.WaitAsync(cancellationToken);
            try
            {
                ThrowIfDisposed();
                foreach (var existing in _sessions.Keys.ToArray())
                {
                    if (!desired.TryGetValue(existing, out var account) ||
                        !_sessions[existing].Matches(account))
                    {
                        var session = _sessions[existing];
                        _sessions.Remove(existing);
                        await session.DisposeAsync();
                    }
                }

                foreach (var account in desired.Values)
                {
                    if (!_sessions.ContainsKey(account.Id))
                    {
                        _sessions.Add(account.Id, new CodexAppServerSession(
                            account,
                            _commandFactory,
                            _log));
                    }
                }
            }
            finally
            {
                _gate.Release();
            }
        }
        finally
        {
            _operationGate.Release();
        }
    }

    public async Task<JsonNode> ReadRateLimitsAsync(
        CodexAppServerAccount account,
        CancellationToken cancellationToken)
    {
        await _operationGate.WaitAsync(cancellationToken);
        try
        {
            var session = await GetSessionAsync(account, cancellationToken);
            return await session.ReadRateLimitsAsync(cancellationToken);
        }
        finally
        {
            _operationGate.Release();
        }
    }

    public async Task<string> RunAutoStartMessageAsync(
        CodexAppServerAccount account,
        string workingDirectory,
        CancellationToken cancellationToken)
    {
        await _operationGate.WaitAsync(cancellationToken);
        try
        {
            var session = await GetSessionAsync(account, cancellationToken);
            return await session.RunAutoStartMessageAsync(workingDirectory, cancellationToken);
        }
        finally
        {
            _operationGate.Release();
        }
    }

    public async Task StopAllAsync()
    {
        await _operationGate.WaitAsync();
        try
        {
            await _gate.WaitAsync();
            try
            {
                foreach (var session in _sessions.Values)
                {
                    await session.DisposeAsync();
                }
                _sessions.Clear();
            }
            finally
            {
                _gate.Release();
            }
        }
        finally
        {
            _operationGate.Release();
        }
    }

    public async ValueTask DisposeAsync()
    {
        await _operationGate.WaitAsync();
        try
        {
            if (_disposed)
            {
                return;
            }

            _disposed = true;
            await _gate.WaitAsync();
            try
            {
                foreach (var session in _sessions.Values)
                {
                    await session.DisposeAsync();
                }
                _sessions.Clear();
            }
            finally
            {
                _gate.Release();
            }
        }
        finally
        {
            _operationGate.Release();
        }
    }

    private async Task<CodexAppServerSession> GetSessionAsync(
        CodexAppServerAccount account,
        CancellationToken cancellationToken)
    {
        await _gate.WaitAsync(cancellationToken);
        try
        {
            ThrowIfDisposed();
            if (_sessions.TryGetValue(account.Id, out var existing) &&
                existing.Matches(account))
            {
                return existing;
            }

            if (existing is not null)
            {
                _sessions.Remove(account.Id);
                await existing.DisposeAsync();
            }

            var session = new CodexAppServerSession(account, _commandFactory, _log);
            _sessions[account.Id] = session;
            return session;
        }
        finally
        {
            _gate.Release();
        }
    }

    private void ThrowIfDisposed()
    {
        ObjectDisposedException.ThrowIf(_disposed, this);
    }
}

internal sealed class CodexAppServerSession : IAsyncDisposable
{
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase
    };

    private readonly CodexAppServerAccount _account;
    private readonly Func<CodexProcessCommand> _commandFactory;
    private readonly Action<string> _log;
    private readonly SemaphoreSlim _operationGate = new(1, 1);
    private readonly ConcurrentDictionary<int, TaskCompletionSource<JsonNode>> _pending = new();
    private readonly StringBuilder _recentProtocolOutput = new();
    private readonly StringBuilder _recentStandardError = new();
    private Process? _process;
    private ProcessJob? _processJob;
    private CancellationTokenSource? _processLifetime;
    private Task _stdoutPump = Task.CompletedTask;
    private Task _stderrPump = Task.CompletedTask;
    private TaskCompletionSource<string>? _activeTurn;
    private StringBuilder? _activeTurnText;
    private int _nextRequestId;
    private bool _disposed;

    public CodexAppServerSession(
        CodexAppServerAccount account,
        Func<CodexProcessCommand> commandFactory,
        Action<string> log)
    {
        _account = account with { CodexHome = NormalizePath(account.CodexHome) };
        _commandFactory = commandFactory;
        _log = log;
    }

    internal int? ProcessId
    {
        get
        {
            try
            {
                return _process is { HasExited: false } ? _process.Id : null;
            }
            catch
            {
                return null;
            }
        }
    }

    public bool Matches(CodexAppServerAccount account) =>
        string.Equals(_account.Id, account.Id, StringComparison.OrdinalIgnoreCase) &&
        string.Equals(_account.CodexHome, NormalizePath(account.CodexHome),
            StringComparison.OrdinalIgnoreCase);

    public async Task<JsonNode> ReadRateLimitsAsync(CancellationToken cancellationToken)
    {
        await _operationGate.WaitAsync(cancellationToken);
        try
        {
            await EnsureStartedAsync("rate-limit-request", cancellationToken);
            return await RequestCoreAsync(
                "account/rateLimits/read",
                null,
                TimeSpan.FromSeconds(30),
                cancellationToken);
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            throw;
        }
        catch (CodexAppServerException)
        {
            // Authentication and other method-level failures do not make the
            // transport unusable, so keep the long-lived session alive.
            throw;
        }
        catch
        {
            await StopProcessAsync(graceful: false, reason: "rate-limit-request-failed");
            throw;
        }
        finally
        {
            _operationGate.Release();
        }
    }

    public async Task<string> RunAutoStartMessageAsync(
        string workingDirectory,
        CancellationToken cancellationToken)
    {
        await _operationGate.WaitAsync(cancellationToken);
        try
        {
            await EnsureStartedAsync("auto-start-message", cancellationToken);
            JsonNode threadResult;
            try
            {
                threadResult = await RequestCoreAsync(
                    "thread/start",
                    new
                    {
                        cwd = workingDirectory,
                        approvalPolicy = "never",
                        sandbox = "readOnly",
                        ephemeral = true,
                        serviceName = "taskbar-widgets"
                    },
                    TimeSpan.FromSeconds(30),
                    cancellationToken);
            }
            catch (CodexAppServerException ex) when (ex.IsInvalidParams)
            {
                // Older app-server builds may not accept ephemeral root threads.
                // Fall back to a persisted thread and delete it after the turn.
                threadResult = await RequestCoreAsync(
                    "thread/start",
                    new
                    {
                        cwd = workingDirectory,
                        approvalPolicy = "never",
                        sandbox = "readOnly",
                        serviceName = "taskbar-widgets"
                    },
                    TimeSpan.FromSeconds(30),
                    cancellationToken);
            }

            var thread = threadResult["thread"] ?? threadResult;
            var threadId = thread["id"]?.GetValue<string>() ??
                           throw new InvalidOperationException("Codex thread/start returned no thread id");
            var ephemeral = thread["ephemeral"]?.GetValue<bool?>() == true;
            _activeTurnText = new StringBuilder();
            _activeTurn = new TaskCompletionSource<string>(
                TaskCreationOptions.RunContinuationsAsynchronously);
            try
            {
                await RequestCoreAsync(
                    "turn/start",
                    new
                    {
                        threadId,
                        input = new[]
                        {
                            new
                            {
                                type = "text",
                                text = "Do not inspect files or call tools. Reply with exactly OK."
                            }
                        }
                    },
                    TimeSpan.FromSeconds(30),
                    cancellationToken);

                return await _activeTurn.Task.WaitAsync(
                    TimeSpan.FromMinutes(2),
                    cancellationToken);
            }
            finally
            {
                _activeTurn = null;
                _activeTurnText = null;
                if (!ephemeral)
                {
                    try
                    {
                        await RequestCoreAsync(
                            "thread/delete",
                            new { threadId },
                            TimeSpan.FromSeconds(15),
                            cancellationToken);
                    }
                    catch
                    {
                        // Deleting the temporary local thread is best effort.
                    }
                }
            }
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            throw;
        }
        catch (CodexAppServerException)
        {
            // A JSON-RPC error is scoped to this operation, not the process.
            throw;
        }
        catch
        {
            await StopProcessAsync(graceful: false, reason: "auto-start-request-failed");
            throw;
        }
        finally
        {
            _operationGate.Release();
        }
    }

    public async ValueTask DisposeAsync()
    {
        await _operationGate.WaitAsync();
        try
        {
            if (_disposed)
            {
                return;
            }

            _disposed = true;
            await StopProcessAsync(graceful: true, reason: "session-disposed");
        }
        finally
        {
            _operationGate.Release();
        }
    }

    private async Task EnsureStartedAsync(
        string startReason,
        CancellationToken cancellationToken)
    {
        ObjectDisposedException.ThrowIf(_disposed, this);
        if (_process is not null)
        {
            try
            {
                if (!_process.HasExited)
                {
                    return;
                }
            }
            catch
            {
                // Recreate the process below.
            }

            await StopProcessAsync(graceful: false, reason: "process-exited");
        }

        Directory.CreateDirectory(_account.CodexHome);
        var command = _commandFactory();
        var start = new ProcessStartInfo
        {
            FileName = command.Path,
            WorkingDirectory = _account.CodexHome,
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            UseShellExecute = false,
            CreateNoWindow = true,
            StandardInputEncoding = new UTF8Encoding(encoderShouldEmitUTF8Identifier: false),
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8
        };
        start.Environment["CODEX_HOME"] = _account.CodexHome;
        start.Environment["CODEX_SQLITE_HOME"] = _account.CodexHome;
        foreach (var argument in command.Arguments)
        {
            start.ArgumentList.Add(argument);
        }
        start.ArgumentList.Add("app-server");

        cancellationToken.ThrowIfCancellationRequested();
        var process = Process.Start(start) ??
                      throw new InvalidOperationException("Failed to start Codex app-server");
        _process = process;
        _processJob = ProcessJob.TryAttach(process);
        _processLifetime = new CancellationTokenSource();
        _recentProtocolOutput.Clear();
        _recentStandardError.Clear();
        _stdoutPump = PumpStandardOutputAsync(process, _processLifetime.Token);
        _stderrPump = PumpStandardErrorAsync(process, _processLifetime.Token);
        _log(
            $"Codex app-server started; account={_account.Id}; pid={process.Id}; " +
            $"transport=stdio; reason={startReason}");

        try
        {
            await RequestCoreAsync(
                "initialize",
                new
                {
                    clientInfo = new
                    {
                        name = "taskbar-widgets",
                        title = "TaskbarWidgets",
                        version = "0.5.38"
                    },
                    capabilities = new
                    {
                        experimentalApi = true,
                        optOutNotificationMethods = Array.Empty<string>()
                    }
                },
                TimeSpan.FromSeconds(15),
                cancellationToken);
            await SendNotificationCoreAsync("initialized", new { }, cancellationToken);
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            await StopProcessAsync(graceful: true, reason: "initialize-canceled");
            throw;
        }
        catch
        {
            await StopProcessAsync(graceful: false, reason: "initialize-failed");
            throw;
        }
    }

    private async Task<JsonNode> RequestCoreAsync(
        string method,
        object? parameters,
        TimeSpan timeout,
        CancellationToken cancellationToken)
    {
        var process = _process ?? throw new InvalidOperationException("Codex app-server is not running");
        if (process.HasExited)
        {
            throw new InvalidOperationException(
                $"Codex app-server exited with code {process.ExitCode}: {ReadRecentStandardError()}");
        }

        var id = Interlocked.Increment(ref _nextRequestId);
        var completion = new TaskCompletionSource<JsonNode>(
            TaskCreationOptions.RunContinuationsAsynchronously);
        if (!_pending.TryAdd(id, completion))
        {
            throw new InvalidOperationException($"Duplicate Codex app-server request id {id}");
        }

        try
        {
            var payload = parameters is null
                ? JsonSerializer.Serialize(new { method, id }, JsonOptions)
                : JsonSerializer.Serialize(new { method, id, @params = parameters }, JsonOptions);
            await process.StandardInput.WriteLineAsync(payload.AsMemory(), cancellationToken);
            await process.StandardInput.FlushAsync(cancellationToken);
            try
            {
                return await completion.Task.WaitAsync(timeout, cancellationToken);
            }
            catch (TimeoutException)
            {
                throw new TimeoutException(
                    $"Codex app-server request {method} timed out after {timeout}. " +
                    $"stdout: {ReadRecentProtocolOutput()}; stderr: {ReadRecentStandardError()}");
            }
        }
        finally
        {
            _pending.TryRemove(id, out _);
        }
    }

    private async Task SendNotificationCoreAsync(
        string method,
        object parameters,
        CancellationToken cancellationToken)
    {
        var process = _process ?? throw new InvalidOperationException("Codex app-server is not running");
        var payload = JsonSerializer.Serialize(new { method, @params = parameters }, JsonOptions);
        await process.StandardInput.WriteLineAsync(payload.AsMemory(), cancellationToken);
        await process.StandardInput.FlushAsync(cancellationToken);
    }

    private async Task PumpStandardOutputAsync(
        Process process,
        CancellationToken cancellationToken)
    {
        Exception? failure = null;
        try
        {
            while (await process.StandardOutput.ReadLineAsync(cancellationToken) is { } line)
            {
                JsonNode? message;
                try
                {
                    message = JsonNode.Parse(line);
                }
                catch
                {
                    AppendDiagnostic(_recentProtocolOutput, line);
                    continue;
                }

                if (message?["id"]?.GetValue<int?>() is { } id)
                {
                    if (!_pending.TryRemove(id, out var completion))
                    {
                        AppendDiagnostic(_recentProtocolOutput, line);
                        continue;
                    }
                    if (message["error"] is { } error)
                    {
                        completion.TrySetException(new CodexAppServerException(error));
                    }
                    else if (message["result"] is { } result)
                    {
                        completion.TrySetResult(result.DeepClone());
                    }
                    else
                    {
                        completion.TrySetException(new InvalidOperationException(
                            $"Codex app-server response {id} had no result"));
                    }
                    continue;
                }

                HandleNotification(message);
            }
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
        }
        catch (Exception ex)
        {
            failure = ex;
        }
        finally
        {
            var exception = failure ?? new EndOfStreamException(
                $"Codex app-server stdout closed; account={_account.Id}");
            FailPending(exception);
            _activeTurn?.TrySetException(exception);
        }
    }

    private async Task PumpStandardErrorAsync(
        Process process,
        CancellationToken cancellationToken)
    {
        try
        {
            while (await process.StandardError.ReadLineAsync(cancellationToken) is { } line)
            {
                if (string.IsNullOrWhiteSpace(line))
                {
                    continue;
                }

                lock (_recentStandardError)
                {
                    if (_recentStandardError.Length > 8_192)
                    {
                        _recentStandardError.Remove(0, _recentStandardError.Length - 4_096);
                    }
                    _recentStandardError.AppendLine(line);
                }
            }
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
        }
        catch
        {
            // Stderr is diagnostic only.
        }
    }

    private void HandleNotification(JsonNode? message)
    {
        var method = message?["method"]?.GetValue<string>();
        if (string.Equals(method, "item/agentMessage/delta", StringComparison.Ordinal))
        {
            AppendTurnText(message?["params"]?["delta"]?.GetValue<string>());
            return;
        }

        if (string.Equals(method, "item/completed", StringComparison.Ordinal))
        {
            var item = message?["params"]?["item"];
            if (string.Equals(item?["type"]?.GetValue<string>(), "agentMessage",
                    StringComparison.OrdinalIgnoreCase) &&
                _activeTurnText is { Length: 0 })
            {
                AppendTurnText(item?["text"]?.GetValue<string>());
            }
            return;
        }

        if (string.Equals(method, "turn/completed", StringComparison.Ordinal))
        {
            var statusNode = message?["params"]?["turn"]?["status"];
            var status = statusNode is JsonValue
                ? statusNode.GetValue<string>()
                : statusNode?["type"]?.GetValue<string>() ?? "completed";
            if (string.Equals(status, "completed", StringComparison.OrdinalIgnoreCase))
            {
                _activeTurn?.TrySetResult(_activeTurnText?.ToString().Trim() ?? "");
            }
            else
            {
                _activeTurn?.TrySetException(new InvalidOperationException(
                    $"Codex auto-start turn completed with status {status}"));
            }
        }
    }

    private void AppendTurnText(string? value)
    {
        if (string.IsNullOrEmpty(value) || _activeTurnText is null ||
            _activeTurnText.Length >= 16_384)
        {
            return;
        }

        var remaining = 16_384 - _activeTurnText.Length;
        _activeTurnText.Append(value, 0, Math.Min(value.Length, remaining));
    }

    private async Task StopProcessAsync(bool graceful, string reason)
    {
        var process = _process;
        var processJob = _processJob;
        var processLifetime = _processLifetime;
        var stdoutPump = _stdoutPump;
        var stderrPump = _stderrPump;
        _process = null;
        _processJob = null;
        _processLifetime = null;
        _stdoutPump = Task.CompletedTask;
        _stderrPump = Task.CompletedTask;

        if (process is null)
        {
            processJob?.Dispose();
            processLifetime?.Dispose();
            return;
        }

        var gracefulExit = false;
        if (graceful)
        {
            try
            {
                process.StandardInput.Close();
                if (process.HasExited)
                {
                    gracefulExit = true;
                }
                else
                {
                    using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(15));
                    await process.WaitForExitAsync(timeout.Token);
                    gracefulExit = true;
                }
            }
            catch
            {
                // A bounded process-tree termination follows below.
            }
        }

        if (!gracefulExit)
        {
            await ProcessTreeLifetime.TerminateAsync(process, TimeSpan.FromSeconds(5));
        }

        processLifetime?.Cancel();
        await AwaitPumpAsync(stdoutPump);
        await AwaitPumpAsync(stderrPump);
        processJob?.Dispose();
        processLifetime?.Dispose();
        var pid = SafeProcessId(process);
        process.Dispose();
        FailPending(new OperationCanceledException("Codex app-server stopped"));
        _activeTurn?.TrySetCanceled();
        _log(
            $"Codex app-server stopped; account={_account.Id}; pid={pid}; " +
            $"graceful={gracefulExit}; reason={reason}");
    }

    private void FailPending(Exception exception)
    {
        foreach (var pair in _pending.ToArray())
        {
            if (_pending.TryRemove(pair.Key, out var completion))
            {
                completion.TrySetException(exception);
            }
        }
    }

    private string ReadRecentStandardError()
    {
        lock (_recentStandardError)
        {
            return _recentStandardError.ToString().Trim();
        }
    }

    private string ReadRecentProtocolOutput()
    {
        lock (_recentProtocolOutput)
        {
            return _recentProtocolOutput.ToString().Trim();
        }
    }

    private static void AppendDiagnostic(StringBuilder target, string value)
    {
        lock (target)
        {
            if (target.Length > 4_096)
            {
                target.Remove(0, target.Length - 2_048);
            }
            target.AppendLine(value);
        }
    }

    private static async Task AwaitPumpAsync(Task pump)
    {
        try
        {
            await pump.WaitAsync(TimeSpan.FromSeconds(2));
        }
        catch
        {
            // Stream draining is diagnostic only and must keep cleanup bounded.
        }
    }

    private static int SafeProcessId(Process process)
    {
        try
        {
            return process.Id;
        }
        catch
        {
            return 0;
        }
    }

    private static string NormalizePath(string path) =>
        Path.GetFullPath(Environment.ExpandEnvironmentVariables(path))
            .TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
}

internal sealed class CodexAppServerException : Exception
{
    public CodexAppServerException(JsonNode error)
        : base(error["message"]?.GetValue<string>() ?? error.ToJsonString())
    {
        Code = error["code"]?.GetValue<int?>();
    }

    public int? Code { get; }
    public bool IsInvalidParams => Code == -32602;
}
