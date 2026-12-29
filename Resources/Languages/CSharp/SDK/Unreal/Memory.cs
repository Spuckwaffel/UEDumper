namespace Unreal;

/// <summary>Reads this process's own memory, for code that runs inside the game. A bad address crashes it.</summary>
public static unsafe class Memory
{
    public static bool Read(ulong address, Span<byte> buffer)
    {
        if (address == 0)
        {
            buffer.Clear();
            return false;
        }

        new ReadOnlySpan<byte>((void*)address, buffer.Length).CopyTo(buffer);
        return true;
    }

    public static bool Write(ulong address, ReadOnlySpan<byte> bytes)
    {
        if (address == 0)
            return false;

        bytes.CopyTo(new Span<byte>((void*)address, bytes.Length));
        return true;
    }

    public static T Read<T>(ulong address) where T : unmanaged
    {
        T value = default;
        Read(address, new Span<byte>(&value, sizeof(T)));

        return value;
    }

    public static bool Write<T>(ulong address, T value) where T : unmanaged => Write(address, new ReadOnlySpan<byte>(&value, sizeof(T)));
}
