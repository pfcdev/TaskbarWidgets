using System.Diagnostics;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

namespace TaskbarWidgets.Loader.Core;

/// <summary>
/// Owns a Windows Job Object that terminates every attached process and its
/// descendants when the job is disposed, including during loader shutdown.
/// </summary>
internal sealed class ProcessJob : IDisposable
{
    private const uint JobObjectLimitJobMemory = 0x00000200;
    private const uint JobObjectLimitKillOnJobClose = 0x00002000;
    private readonly SafeFileHandle _handle;

    private ProcessJob(SafeFileHandle handle) => _handle = handle;

    public static ProcessJob? TryAttach(Process process, long? memoryLimitBytes = null)
    {
        SafeFileHandle? handle = null;
        try
        {
            handle = new SafeFileHandle(CreateJobObject(IntPtr.Zero, null), ownsHandle: true);
            if (handle.IsInvalid)
            {
                handle.Dispose();
                return null;
            }

            var limitFlags = JobObjectLimitKillOnJobClose;
            nuint jobMemoryLimit = 0;
            if (memoryLimitBytes is > 0)
            {
                limitFlags |= JobObjectLimitJobMemory;
                jobMemoryLimit = checked((nuint)memoryLimitBytes.Value);
            }

            var information = new JobObjectExtendedLimitInformation
            {
                BasicLimitInformation = new JobObjectBasicLimitInformation
                {
                    LimitFlags = limitFlags
                },
                JobMemoryLimit = jobMemoryLimit
            };
            var size = Marshal.SizeOf<JobObjectExtendedLimitInformation>();
            var pointer = Marshal.AllocHGlobal(size);
            try
            {
                Marshal.StructureToPtr(information, pointer, false);
                if (!SetInformationJobObject(handle, 9, pointer, (uint)size) ||
                    !AssignProcessToJobObject(handle, process.Handle))
                {
                    handle.Dispose();
                    return null;
                }
                return new ProcessJob(handle);
            }
            finally
            {
                Marshal.FreeHGlobal(pointer);
            }
        }
        catch
        {
            handle?.Dispose();
            return null;
        }
    }

    public void Dispose() => _handle.Dispose();

    [StructLayout(LayoutKind.Sequential)]
    private struct JobObjectBasicLimitInformation
    {
        public long PerProcessUserTimeLimit;
        public long PerJobUserTimeLimit;
        public uint LimitFlags;
        public nuint MinimumWorkingSetSize;
        public nuint MaximumWorkingSetSize;
        public uint ActiveProcessLimit;
        public nuint Affinity;
        public uint PriorityClass;
        public uint SchedulingClass;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct IoCounters
    {
        public ulong ReadOperationCount;
        public ulong WriteOperationCount;
        public ulong OtherOperationCount;
        public ulong ReadTransferCount;
        public ulong WriteTransferCount;
        public ulong OtherTransferCount;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct JobObjectExtendedLimitInformation
    {
        public JobObjectBasicLimitInformation BasicLimitInformation;
        public IoCounters IoInfo;
        public nuint ProcessMemoryLimit;
        public nuint JobMemoryLimit;
        public nuint PeakProcessMemoryUsed;
        public nuint PeakJobMemoryUsed;
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr CreateJobObject(IntPtr securityAttributes, string? name);

    [DllImport("kernel32.dll")]
    private static extern bool SetInformationJobObject(
        SafeFileHandle job,
        int informationClass,
        IntPtr information,
        uint informationLength);

    [DllImport("kernel32.dll")]
    private static extern bool AssignProcessToJobObject(
        SafeFileHandle job,
        IntPtr process);
}
