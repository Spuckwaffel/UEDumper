using System.Diagnostics;
using System.Runtime.InteropServices;

namespace Unreal;

internal sealed unsafe class WindowsPlatform : IPlatform
{
    private const uint ProcessAccess = 0x0008 | 0x0010 | 0x0020 | 0x1000;
    private const uint SnapshotModules = 0x8 | 0x10;
    private const int AccessDenied = 5;

    private readonly int id;
    private readonly nint handle;

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct ModuleEntry
    {
        public int Size;
        public int ModuleId;
        public int ProcessId;
        public int GlobalUsage;
        public int ProcessUsage;
        public nint Base;
        public int Length;
        public nint Handle;

        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
        public string Name;

        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)]
        public string Path;
    }

    [DllImport("kernel32", SetLastError = true)]
    private static extern nint OpenProcess(uint access, bool inherit, int id);

    [DllImport("kernel32")]
    private static extern bool CloseHandle(nint handle);

    [DllImport("kernel32")]
    private static extern bool ReadProcessMemory(nint process, void* address, void* buffer, nuint size, out nuint done);

    [DllImport("kernel32")]
    private static extern bool WriteProcessMemory(nint process, void* address, void* buffer, nuint size, out nuint done);

    [DllImport("kernel32")]
    private static extern nint CreateToolhelp32Snapshot(uint flags, int id);

    [DllImport("kernel32", CharSet = CharSet.Unicode)]
    private static extern bool Module32FirstW(nint snapshot, ref ModuleEntry entry);

    [DllImport("kernel32", CharSet = CharSet.Unicode)]
    private static extern bool Module32NextW(nint snapshot, ref ModuleEntry entry);

    public WindowsPlatform(int id)
    {
        this.id = id;
        handle = OpenProcess(ProcessAccess, false, id);

        if (handle == 0)
            throw new AttachException(Marshal.GetLastPInvokeError() == AccessDenied ? AttachError.AccessDenied : AttachError.NotFound);

        var modules = Modules();

        if (modules.Count == 0)
        {
            CloseHandle(handle);
            throw new AttachException(AttachError.NoMainModule);
        }

        ProcessName = modules[0].Name;
        MainModule = (ulong)modules[0].Base;
    }

    public string ProcessName { get; }

    public ulong MainModule { get; }

    public void Dispose() => CloseHandle(handle);

    public static int FindProcess(string name)
    {
        var wanted = name.EndsWith(".exe", StringComparison.OrdinalIgnoreCase) ? name[..^4] : name;

        return Process.GetProcessesByName(wanted).Where(process => process.Id != Environment.ProcessId).OrderByDescending(process => process.WorkingSet64).FirstOrDefault()?.Id ?? 0;
    }

    public ulong FindModule(string name) => (ulong)Modules().FirstOrDefault(module => name.Equals(module.Name, StringComparison.OrdinalIgnoreCase)).Base;

    public bool Read(ulong address, byte* buffer, int size) => ReadProcessMemory(handle, (void*)address, buffer, (nuint)size, out var done) && done == (nuint)size;

    public bool Write(ulong address, byte* bytes, int size) => WriteProcessMemory(handle, (void*)address, bytes, (nuint)size, out var done) && done == (nuint)size;

    private List<ModuleEntry> Modules()
    {
        var modules = new List<ModuleEntry>();
        var snapshot = CreateToolhelp32Snapshot(SnapshotModules, id);

        if (snapshot == -1)
            return modules;

        var entry = new ModuleEntry { Size = Marshal.SizeOf<ModuleEntry>() };

        for (var found = Module32FirstW(snapshot, ref entry); found; found = Module32NextW(snapshot, ref entry))
            modules.Add(entry);

        CloseHandle(snapshot);
        return modules;
    }
}
