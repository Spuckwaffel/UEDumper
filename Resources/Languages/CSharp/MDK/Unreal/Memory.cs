namespace Unreal;

public enum AttachError
{
    NotFound,
    AccessDenied,
    NoMainModule,
}

public sealed class AttachException(AttachError error) : Exception(error switch
{
    AttachError.NotFound => "the process was not found",
    AttachError.AccessDenied => "access was denied (run as administrator or root, or allow ptrace)",
    _ => "the main module of the process was not found",
})
{
    public AttachError Error { get; } = error;
}

internal interface IPlatform : IDisposable
{
    string ProcessName { get; }

    ulong MainModule { get; }

    ulong FindModule(string name);

    unsafe bool Read(ulong address, byte* buffer, int size);

    unsafe bool Write(ulong address, byte* bytes, int size);
}

/// <summary>Finds the game, attaches to it and reads and writes its memory.</summary>
public static unsafe class Memory
{
    private const int PageSize = 0x1000;

    private static readonly Dictionary<string, ulong> modules = new(StringComparer.OrdinalIgnoreCase);
    private static IPlatform? platform;

    public static bool IsAttached => platform is not null;

    public static int ProcessId { get; private set; }

    public static string ProcessName => platform?.ProcessName ?? "";

    /// <summary>Attaches to a process by name or PID. With several of the same name, the largest one is used.</summary>
    public static void Attach(string nameOrId)
    {
        Detach();

        if (!int.TryParse(nameOrId, out var id))
            id = OperatingSystem.IsWindows() ? WindowsPlatform.FindProcess(nameOrId) : LinuxPlatform.FindProcess(nameOrId);

        if (id == 0)
            throw new AttachException(AttachError.NotFound);

        platform = OperatingSystem.IsWindows() ? new WindowsPlatform(id) : new LinuxPlatform(id);
        ProcessId = id;
    }

    public static void Detach()
    {
        platform?.Dispose();
        platform = null;
        ProcessId = 0;
        modules.Clear();
    }

    /// <summary>Address of a loaded module, 0 if there is none. An empty name is the main module.</summary>
    public static ulong ModuleBase(string name = "")
    {
        if (platform is null || name.Length == 0)
            return platform?.MainModule ?? 0;

        lock (modules)
        {
            if (modules.TryGetValue(name, out var known))
                return known;

            var address = platform.FindModule(name);

            if (address != 0)
                modules[name] = address;

            return address;
        }
    }

    /// <summary>Fills the buffer from the game. Pages that can't be read become zeros, and the result is false then.</summary>
    public static bool Read(ulong address, Span<byte> buffer)
    {
        var target = platform;

        if (target is null || address == 0)
        {
            buffer.Clear();
            return false;
        }

        if (buffer.IsEmpty)
            return true;

        fixed (byte* bytes = buffer)
        {
            if (target.Read(address, bytes, buffer.Length))
                return true;

            var isComplete = true;

            for (var done = 0; done < buffer.Length;)
            {
                var current = address + (ulong)done;
                var length = Math.Min(buffer.Length - done, PageSize - (int)(current % PageSize));

                if (!target.Read(current, bytes + done, length))
                {
                    buffer.Slice(done, length).Clear();
                    isComplete = false;
                }

                done += length;
            }

            return isComplete;
        }
    }

    public static bool Write(ulong address, ReadOnlySpan<byte> bytes)
    {
        if (platform is null || address == 0)
            return false;

        fixed (byte* source = bytes)
            return platform.Write(address, source, bytes.Length);
    }

    public static T Read<T>(ulong address) where T : unmanaged
    {
        T value = default;
        Read(address, new Span<byte>(&value, sizeof(T)));

        return value;
    }

    public static bool Write<T>(ulong address, T value) where T : unmanaged => Write(address, new ReadOnlySpan<byte>(&value, sizeof(T)));
}
