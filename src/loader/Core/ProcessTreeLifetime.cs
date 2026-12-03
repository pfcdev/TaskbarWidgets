using System.Diagnostics;

namespace TaskbarWidgets.Loader.Core;

internal static class ProcessTreeLifetime
{
    public static async Task<bool> TerminateAsync(Process process, TimeSpan timeout)
    {
        try
        {
            if (!process.HasExited)
            {
                process.Kill(entireProcessTree: true);
            }
        }
        catch (InvalidOperationException)
        {
            // The process exited between the state check and the kill request.
        }
        catch
        {
            // A Job Object may already be terminating the tree. Still wait below.
        }

        try
        {
            if (process.HasExited)
            {
                return true;
            }

            using var cts = new CancellationTokenSource(timeout);
            await process.WaitForExitAsync(cts.Token);
            return true;
        }
        catch (OperationCanceledException)
        {
            return false;
        }
        catch (InvalidOperationException)
        {
            return true;
        }
        catch
        {
            return false;
        }
    }
}
