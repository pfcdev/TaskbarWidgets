using System.Diagnostics;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace TaskbarWidgets.Loader.Core;

internal static class CodexSessionStateReader
{
    private const int RecentLineLimit = 500;

    public static CodexTaskSnapshot ReadLatest(string codexHome)
    {
        var sessionsRoot = Path.Combine(codexHome, "sessions");
        if (!Directory.Exists(sessionsRoot))
        {
            return CodexTaskSnapshot.Idle();
        }

        var latestSession = Directory.EnumerateFiles(sessionsRoot, "*.jsonl",
                SearchOption.AllDirectories)
            .Select(path => new FileInfo(path))
            .OrderByDescending(file => file.LastWriteTimeUtc)
            .FirstOrDefault();
        return latestSession is null
            ? CodexTaskSnapshot.Idle()
            : ReadSession(latestSession.FullName, latestSession.LastWriteTimeUtc);
    }

    internal static CodexTaskSnapshot ReadSession(string path, DateTime lastWriteTimeUtc)
    {
        string state = "IDLE";
        string label = "IDLE";
        string? title = null;
        string? rawSource = null;
        string? originator = null;
        string? workingDirectory = null;
        long updatedAtUnix = new DateTimeOffset(lastWriteTimeUtc).ToUnixTimeSeconds();
        var openToolCalls = new HashSet<string>(StringComparer.Ordinal);

        foreach (var line in ReadRecentLines(path, RecentLineLimit))
        {
            JsonNode? node;
            try
            {
                node = JsonNode.Parse(line);
            }
            catch
            {
                continue;
            }

            var timestamp = node?["timestamp"]?.GetValue<DateTimeOffset?>();
            if (timestamp is not null)
            {
                updatedAtUnix = timestamp.Value.ToUnixTimeSeconds();
            }

            var type = node?["type"]?.GetValue<string>() ?? "";
            var payload = node?["payload"];
            var payloadType = payload?["type"]?.GetValue<string>() ?? "";

            if (string.Equals(type, "session_meta", StringComparison.OrdinalIgnoreCase))
            {
                rawSource = FirstNonEmptyString(payload?["source"], node?["source"])
                            ?? rawSource;
                originator = FirstNonEmptyString(payload?["originator"], node?["originator"])
                             ?? originator;
                workingDirectory = FirstNonEmptyString(payload?["cwd"], node?["cwd"])
                                   ?? workingDirectory;
                continue;
            }

            if (payloadType == "user_message")
            {
                title = FirstNonEmptyString(payload?["message"], payload?["text"],
                    payload?["content"]) ?? title;
                state = "RUN";
                label = "RUN";
                continue;
            }

            if (type == "event_msg" && IsAny(payloadType,
                    "task_started", "turn_started"))
            {
                state = "RUN";
                label = "RUN";
                continue;
            }

            if (type == "response_item" && IsToolCall(payloadType))
            {
                openToolCalls.Add(GetCallId(payload) ?? $"anonymous-{openToolCalls.Count}");
                state = "TOOL";
                label = "TOOL";
                continue;
            }

            if (type == "response_item" && IsToolCallOutput(payloadType))
            {
                var callId = GetCallId(payload);
                if (!string.IsNullOrWhiteSpace(callId))
                {
                    openToolCalls.Remove(callId);
                }
                else if (openToolCalls.Count > 0)
                {
                    openToolCalls.Remove(openToolCalls.First());
                }

                state = openToolCalls.Count > 0 ? "TOOL" : "RUN";
                label = state;
                continue;
            }

            if (type == "response_item" && payloadType == "reasoning")
            {
                state = openToolCalls.Count > 0 ? "TOOL" : "RUN";
                label = state;
                continue;
            }

            if ((type == "event_msg" && payloadType == "agent_message") ||
                (type == "response_item" && payloadType == "message"))
            {
                var phase = payload?["phase"]?.GetValue<string>();
                state = string.Equals(phase, "final_answer",
                    StringComparison.OrdinalIgnoreCase) ? "IDLE" : "RUN";
                label = state;
                continue;
            }

            if (type == "event_msg" && IsAny(payloadType,
                    "task_complete", "turn_complete", "turn_completed"))
            {
                state = "IDLE";
                label = "DONE";
                openToolCalls.Clear();
                continue;
            }

            if (type == "event_msg" && IsAny(payloadType,
                    "turn_aborted", "turn_interrupted"))
            {
                state = "STOP";
                label = "STOP";
                openToolCalls.Clear();
            }
        }

        if (openToolCalls.Count > 0)
        {
            state = "TOOL";
            label = "TOOL";
        }

        var project = ProjectName(workingDirectory);
        return new CodexTaskSnapshot(
            state,
            label,
            Shorten(title),
            ResolveSource(rawSource, originator, project),
            project,
            updatedAtUnix);
    }

    private static bool IsToolCall(string payloadType) =>
        payloadType.EndsWith("_call", StringComparison.OrdinalIgnoreCase) &&
        !payloadType.EndsWith("_call_output", StringComparison.OrdinalIgnoreCase);

    private static bool IsToolCallOutput(string payloadType) =>
        payloadType.EndsWith("_call_output", StringComparison.OrdinalIgnoreCase);

    private static string? GetCallId(JsonNode? payload) =>
        FirstNonEmptyString(payload?["call_id"], payload?["id"]);

    private static bool IsAny(string value, params string[] candidates) =>
        candidates.Any(candidate => string.Equals(value, candidate,
            StringComparison.OrdinalIgnoreCase));

    private static IEnumerable<string> ReadRecentLines(string path, int maxLines)
    {
        var queue = new Queue<string>(maxLines);
        using var stream = new FileStream(path, FileMode.Open, FileAccess.Read,
            FileShare.ReadWrite | FileShare.Delete);
        using var reader = new StreamReader(stream, Encoding.UTF8);
        while (reader.ReadLine() is { } line)
        {
            if (queue.Count == maxLines)
            {
                queue.Dequeue();
            }

            queue.Enqueue(line);
        }

        return queue;
    }

    private static string? FirstNonEmptyString(params JsonNode?[] nodes)
    {
        foreach (var node in nodes)
        {
            if (node is null)
            {
                continue;
            }

            var value = node.GetValueKind() == JsonValueKind.String
                ? node.GetValue<string>()
                : node.ToJsonString();
            if (!string.IsNullOrWhiteSpace(value))
            {
                return value.Trim();
            }
        }

        return null;
    }

    private static string? Shorten(string? value)
    {
        if (string.IsNullOrWhiteSpace(value))
        {
            return null;
        }

        value = value.Replace("\r", " ").Replace("\n", " ").Trim();
        while (value.Contains("  ", StringComparison.Ordinal))
        {
            value = value.Replace("  ", " ");
        }

        return value.Length <= 48 ? value : $"{value[..45]}...";
    }

    private static string? ProjectName(string? workingDirectory)
    {
        if (string.IsNullOrWhiteSpace(workingDirectory))
        {
            return null;
        }

        try
        {
            var trimmed = workingDirectory.TrimEnd(Path.DirectorySeparatorChar,
                Path.AltDirectorySeparatorChar);
            return Shorten(Path.GetFileName(trimmed));
        }
        catch
        {
            return null;
        }
    }

    private static string ResolveSource(string? rawSource,
                                        string? originator,
                                        string? project)
    {
        if (string.Equals(rawSource, "cli", StringComparison.OrdinalIgnoreCase))
        {
            return "Codex CLI";
        }

        if (string.Equals(rawSource, "exec", StringComparison.OrdinalIgnoreCase))
        {
            return "Codex Exec";
        }

        if (string.Equals(rawSource, "appServer", StringComparison.OrdinalIgnoreCase))
        {
            return "Codex App";
        }

        if (string.Equals(rawSource, "vscode", StringComparison.OrdinalIgnoreCase) ||
            string.Equals(originator, "codex_vscode", StringComparison.OrdinalIgnoreCase))
        {
            var antigravity = InspectIdeWindows(["Antigravity", "Antigravity IDE"], project);
            var visualStudioCode = InspectIdeWindows(["Code"], project);
            if (antigravity.ProjectMatch && !visualStudioCode.ProjectMatch)
            {
                return "Antigravity";
            }

            if (visualStudioCode.ProjectMatch && !antigravity.ProjectMatch)
            {
                return "VS Code";
            }

            if (antigravity.Any && !visualStudioCode.Any)
            {
                return "Antigravity";
            }

            if (visualStudioCode.Any && !antigravity.Any)
            {
                return "VS Code";
            }

            return "Codex IDE";
        }

        return "Codex";
    }

    private static IdeWindowMatch InspectIdeWindows(
        string[] processNames,
        string? project)
    {
        var hasWindow = false;
        foreach (var processName in processNames)
        {
            foreach (var process in Process.GetProcessesByName(processName))
            {
                using (process)
                {
                    try
                    {
                        if (process.HasExited || process.MainWindowHandle == IntPtr.Zero)
                        {
                            continue;
                        }

                        hasWindow = true;
                        if (!string.IsNullOrWhiteSpace(project) &&
                            process.MainWindowTitle.Contains(project,
                                StringComparison.OrdinalIgnoreCase))
                        {
                            return new IdeWindowMatch(true, true);
                        }
                    }
                    catch
                    {
                        // Processes can exit while the snapshot is being read.
                    }
                }
            }
        }

        return new IdeWindowMatch(hasWindow,
            string.IsNullOrWhiteSpace(project) && hasWindow);
    }

    private sealed record IdeWindowMatch(bool Any, bool ProjectMatch);
}

internal sealed record CodexTaskSnapshot(
    string State,
    string Label,
    string? Title,
    string Source,
    string? Project,
    long UpdatedAtUnix)
{
    public static CodexTaskSnapshot Idle() =>
        new("IDLE", "IDLE", null, "Codex", null,
            DateTimeOffset.UtcNow.ToUnixTimeSeconds());
}
