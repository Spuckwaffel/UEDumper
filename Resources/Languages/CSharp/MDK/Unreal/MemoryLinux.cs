using System.Globalization;
using System.Runtime.InteropServices;
using System.Text;

namespace Unreal;

internal sealed unsafe class LinuxPlatform : IPlatform
{
    private const int CommLength = 15;
    private const int NotPermitted = 1;
    private const int AccessDenied = 13;
    private const uint ElfSignature = 0x464C457F;
    private const uint DosSignature = 0x5A4D;

    private readonly int id;

    private readonly record struct Mapping(ulong Start, ulong FileOffset, string Path);

    [StructLayout(LayoutKind.Sequential)]
    private struct IoVector
    {
        public void* Base;
        public nuint Length;
    }

    [DllImport("libc", SetLastError = true)]
    private static extern nint process_vm_readv(int process, IoVector* local, nuint localCount, IoVector* remote, nuint remoteCount, nuint flags);

    [DllImport("libc", SetLastError = true)]
    private static extern nint process_vm_writev(int process, IoVector* local, nuint localCount, IoVector* remote, nuint remoteCount, nuint flags);

    public LinuxPlatform(int id)
    {
        this.id = id;

        var mappings = Mappings();

        if (mappings.Count == 0)
            throw new AttachException(AttachError.AccessDenied);

        byte probe;

        if (!Read(mappings[0].Start, &probe, 1) && Marshal.GetLastPInvokeError() is NotPermitted or AccessDenied)
            throw new AttachException(AttachError.AccessDenied);

        var executable = ExecutablePath(id);
        ProcessName = NameOf(id);

        MainModule = LowestImage(mappings, IsWineExecutable);

        if (MainModule == 0)
            MainModule = LowestImage(mappings, mapping => NameMatches(BaseName(mapping.Path), ProcessName));

        if (MainModule == 0)
            MainModule = LowestImage(mappings, mapping => mapping.Path == executable);

        if (MainModule == 0)
            throw new AttachException(AttachError.NoMainModule);
    }

    public string ProcessName { get; }

    public ulong MainModule { get; }

    public void Dispose()
    {
    }

    public static int FindProcess(string name)
        => Directory.EnumerateDirectories("/proc")
            .Select(path => int.TryParse(Path.GetFileName(path), out var candidate) ? candidate : 0)
            .Where(candidate => candidate != 0 && candidate != Environment.ProcessId && ProcessMatches(candidate, name))
            .OrderByDescending(ResidentPages)
            .FirstOrDefault();

    public bool Read(ulong address, byte* buffer, int size)
    {
        var local = new IoVector { Base = buffer, Length = (nuint)size };
        var remote = new IoVector { Base = (void*)address, Length = (nuint)size };

        return process_vm_readv(id, &local, 1, &remote, 1, 0) == size;
    }

    public bool Write(ulong address, byte* bytes, int size)
    {
        var local = new IoVector { Base = bytes, Length = (nuint)size };
        var remote = new IoVector { Base = (void*)address, Length = (nuint)size };

        if (process_vm_writev(id, &local, 1, &remote, 1, 0) == size)
            return true;

        try
        {
            using var memory = new FileStream($"/proc/{id}/mem", FileMode.Open, FileAccess.Write, FileShare.ReadWrite, 0);
            memory.Seek((long)address, SeekOrigin.Begin);
            memory.Write(new ReadOnlySpan<byte>(bytes, size));

            return true;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            return false;
        }
    }

    public ulong FindModule(string name)
    {
        var images = Mappings().Where(mapping => BaseName(mapping.Path).Equals(name, StringComparison.OrdinalIgnoreCase)).OrderBy(mapping => mapping.Start).ToList();

        if (images.Count == 0)
            return 0;

        if (images.Count(mapping => mapping.FileOffset == 0) >= 2)
        {
            for (var index = 0; index + 1 < images.Count; index++)
            {
                if (images[index].FileOffset == 0 && images[index + 1].Start < images[index].Start + ElfImageSize(images[index].Start))
                    return images[index].Start;
            }
        }

        return images[0].Start;
    }

    private static string ReadText(int process, string entry)
    {
        try
        {
            return Encoding.UTF8.GetString(File.ReadAllBytes($"/proc/{process}/{entry}"));
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            return "";
        }
    }

    private static string BaseName(string path) => path[(path.LastIndexOfAny(['/', '\\']) + 1)..];

    private static string ArgumentZero(int process) => ReadText(process, "cmdline").Split('\0')[0];

    private static string Comm(int process) => ReadText(process, "comm").TrimEnd('\n');

    private static string ExecutablePath(int process)
    {
        try
        {
            return new FileInfo($"/proc/{process}/exe").LinkTarget ?? "";
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            return "";
        }
    }

    private static string NameOf(int process)
    {
        var comm = Comm(process);

        foreach (var path in new[] { ExecutablePath(process), ArgumentZero(process) })
        {
            var name = BaseName(path);

            if (name.Length != 0 && name.StartsWith(comm, StringComparison.OrdinalIgnoreCase))
                return name;
        }

        var argument = BaseName(ArgumentZero(process));

        return argument.EndsWith(".exe", StringComparison.OrdinalIgnoreCase) ? argument : comm;
    }

    private static string WithoutExtension(string name) => name.EndsWith(".exe", StringComparison.OrdinalIgnoreCase) ? name[..^4] : name;

    private static bool NameMatches(string candidate, string wanted) => candidate.Length != 0 && WithoutExtension(candidate).Equals(WithoutExtension(wanted), StringComparison.OrdinalIgnoreCase);

    private static bool ProcessMatches(int process, string wanted)
    {
        if (NameMatches(BaseName(ArgumentZero(process)), wanted) || NameMatches(BaseName(ExecutablePath(process)), wanted))
            return true;

        var comm = Comm(process);

        return comm.Length >= CommLength && wanted.StartsWith(comm, StringComparison.OrdinalIgnoreCase);
    }

    private static long ResidentPages(int process)
    {
        var parts = ReadText(process, "statm").Split(' ');

        return parts.Length > 1 && long.TryParse(parts[1], out var pages) ? pages : 0;
    }

    private List<Mapping> Mappings()
    {
        string[] lines;

        try
        {
            lines = File.ReadAllLines($"/proc/{id}/maps");
        }
        catch (UnauthorizedAccessException)
        {
            throw new AttachException(AttachError.AccessDenied);
        }
        catch (IOException)
        {
            throw new AttachException(AttachError.NotFound);
        }

        var mappings = new List<Mapping>();

        foreach (var line in lines)
        {
            var parts = line.Split(' ', 6, StringSplitOptions.RemoveEmptyEntries);

            if (parts.Length < 6 || parts[5].StartsWith('['))
                continue;

            var start = ulong.Parse(parts[0].AsSpan(0, parts[0].IndexOf('-')), NumberStyles.HexNumber);
            mappings.Add(new(start, ulong.Parse(parts[2], NumberStyles.HexNumber), parts[5].Trim()));
        }

        return mappings;
    }

    private T Number<T>(ulong address) where T : unmanaged
    {
        T value = default;

        return Read(address, (byte*)&value, sizeof(T)) ? value : default;
    }

    private ulong ElfImageSize(ulong address)
    {
        const uint loadSegment = 1;
        const int headerSize = 56;

        if (Number<uint>(address) != ElfSignature || Number<byte>(address + 4) != 2)
            return 0;

        var segments = address + Number<ulong>(address + 32);
        var count = Number<ushort>(address + 56);
        ulong size = 0;

        for (var index = 0; index < count; index++)
        {
            var segment = segments + (ulong)(index * headerSize);

            if (Number<uint>(segment) == loadSegment)
                size = Math.Max(size, Number<ulong>(segment + 16) + Number<ulong>(segment + 40));
        }

        return size;
    }

    private bool IsWineExecutable(Mapping mapping)
    {
        const uint peSignature = 0x4550;
        const ushort dllFlag = 0x2000;
        const ushort pe32Plus = 0x20B;

        if (!mapping.Path.StartsWith("/memfd:") || mapping.FileOffset != 0 || Number<ushort>(mapping.Start) != DosSignature)
            return false;

        var header = mapping.Start + Number<uint>(mapping.Start + 0x3C);

        return Number<uint>(header) == peSignature && Number<ushort>(header + 24) == pe32Plus && (Number<ushort>(header + 22) & dllFlag) == 0 && Number<ulong>(header + 48) == mapping.Start;
    }

    private ulong LowestImage(List<Mapping> mappings, Func<Mapping, bool> matches)
    {
        var images = mappings.Where(mapping => mapping.FileOffset == 0 && matches(mapping) && (Number<ushort>(mapping.Start) == DosSignature || Number<uint>(mapping.Start) == ElfSignature)).ToList();

        bool IsFileView(Mapping view)
        {
            var size = ElfImageSize(view.Start);

            return size != 0 && !mappings.Any(mapping => mapping.Path == view.Path && mapping.Start > view.Start && mapping.Start < view.Start + size);
        }

        var loaded = images.Where(image => !IsFileView(image)).ToList();

        return (loaded.Count != 0 ? loaded : images).Select(image => image.Start).DefaultIfEmpty(0ul).Min();
    }
}
