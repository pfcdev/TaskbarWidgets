namespace TaskbarWidgets.Loader.Core;

internal enum CodexRateLimitAutoStartDecision
{
    Disabled,
    WaitingForWindow,
    AlreadyHandled,
    CodexBusy,
    Due
}

internal static class CodexRateLimitAutoStartPolicy
{
    internal const long GracePeriodSeconds = 20;
    internal const long EmptyWindowToleranceSeconds = 120;

    internal static CodexRateLimitAutoStartDecision EvaluateEmptyWindow(
        bool enabled,
        double? usedPercent,
        long? windowMinutes,
        long? observedResetAtUnix,
        long lastEmptyWindowAttemptAtUnix,
        long nowUnix,
        string? taskState)
    {
        if (!enabled)
        {
            return CodexRateLimitAutoStartDecision.Disabled;
        }

        if (usedPercent is null or > 0 ||
            windowMinutes is null or <= 0 ||
            observedResetAtUnix is null or <= 0)
        {
            return CodexRateLimitAutoStartDecision.WaitingForWindow;
        }

        var windowSeconds = checked(windowMinutes.Value * 60);
        var remainingSeconds = observedResetAtUnix.Value - nowUnix;
        if (Math.Abs(remainingSeconds - windowSeconds) > EmptyWindowToleranceSeconds)
        {
            return CodexRateLimitAutoStartDecision.WaitingForWindow;
        }

        // A zero-usage account reports a reset that continually remains one full
        // window in the future. Keep one durable attempt per window so that this
        // rolling timestamp cannot cause a message on every refresh.
        if (lastEmptyWindowAttemptAtUnix > 0 &&
            nowUnix - lastEmptyWindowAttemptAtUnix <
            windowSeconds - EmptyWindowToleranceSeconds)
        {
            return CodexRateLimitAutoStartDecision.AlreadyHandled;
        }

        if (IsCodexBusy(taskState))
        {
            return CodexRateLimitAutoStartDecision.CodexBusy;
        }

        return CodexRateLimitAutoStartDecision.Due;
    }

    internal static CodexRateLimitAutoStartDecision Evaluate(
        bool enabled,
        long scheduledResetAtUnix,
        long lastAttemptedResetAtUnix,
        long nowUnix,
        string? taskState)
    {
        if (!enabled)
        {
            return CodexRateLimitAutoStartDecision.Disabled;
        }

        if (scheduledResetAtUnix <= 0 ||
            nowUnix < scheduledResetAtUnix + GracePeriodSeconds)
        {
            return CodexRateLimitAutoStartDecision.WaitingForWindow;
        }

        if (lastAttemptedResetAtUnix >= scheduledResetAtUnix)
        {
            return CodexRateLimitAutoStartDecision.AlreadyHandled;
        }

        if (IsCodexBusy(taskState))
        {
            return CodexRateLimitAutoStartDecision.CodexBusy;
        }

        return CodexRateLimitAutoStartDecision.Due;
    }

    internal static long SelectSchedule(
        long currentResetAtUnix,
        long lastAttemptedResetAtUnix,
        long observedResetAtUnix,
        long nowUnix)
    {
        if (observedResetAtUnix <= 0)
        {
            return currentResetAtUnix;
        }

        if (currentResetAtUnix <= 0 ||
            lastAttemptedResetAtUnix >= currentResetAtUnix ||
            currentResetAtUnix > nowUnix ||
            observedResetAtUnix > currentResetAtUnix)
        {
            return observedResetAtUnix;
        }

        // Do not replace an expired, unhandled window with an older/stale value.
        return currentResetAtUnix;
    }

    private static bool IsCodexBusy(string? taskState) =>
        string.Equals(taskState, "RUN", StringComparison.OrdinalIgnoreCase) ||
        string.Equals(taskState, "TOOL", StringComparison.OrdinalIgnoreCase);
}
