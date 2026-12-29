using System.Collections;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Unreal;

/// <summary>Path of a type in the engine and the distance between two of them in an array.</summary>
[AttributeUsage(AttributeTargets.Class | AttributeTargets.Struct, Inherited = false)]
public sealed class UnrealType(string path, int stride) : Attribute
{
    public string Path { get; } = path;
    public int Stride { get; } = stride;
}

/// <summary>
/// An object in the game. Its memory is copied when a property is read for the first time;
/// <see cref="Refresh"/> makes the next property read it again.
/// </summary>
public class UnrealObject : IEquatable<UnrealObject>
{
    private byte[]? data;

    public ulong Address { get; private set; }

    protected virtual int ObjectSize => 0;

    public static T? At<T>(ulong address) where T : UnrealObject, new() => address == 0 ? null : new T { Address = address };

    public T Cast<T>() where T : UnrealObject, new() => new() { Address = Address };

    public void Refresh() => data = null;

    protected ReadOnlySpan<byte> Data(int offset, int size)
    {
        if (data is null)
        {
            data = new byte[ObjectSize];
            Memory.Read(Address, data);
            DecryptMembers(data);
        }

        return data.AsSpan(offset, size);
    }

    /// <summary>Decrypts the encrypted members after the memory was copied.</summary>
    protected virtual void DecryptMembers(Span<byte> data)
    {
    }

    protected void SetValue<T>(int offset, T value) where T : unmanaged
    {
        Memory.Write(Address + (ulong)offset, value);
        data = null;
    }

    protected void SetBit(int offset, int bit, bool value)
    {
        var current = Memory.Read<byte>(Address + (ulong)offset);
        SetValue(offset, (byte)(value ? current | 1 << bit : current & ~(1 << bit)));
    }

    protected void SetObject(int offset, UnrealObject? value)
    {
        var address = value?.Address ?? 0;

        if (Layout.PointerSize == 4)
            SetValue(offset, (uint)address);
        else
            SetValue(offset, address);
    }

    public bool Equals(UnrealObject? other) => other is not null && other.Address == Address;

    public override bool Equals(object? other) => Equals(other as UnrealObject);

    public override int GetHashCode() => Address.GetHashCode();

    public override string ToString() => $"0x{Address:X}";

    public static bool operator ==(UnrealObject? left, UnrealObject? right) => left is null ? right is null : left.Equals(right);

    public static bool operator !=(UnrealObject? left, UnrealObject? right) => !(left == right);
}

public delegate T ElementReader<out T>(ReadOnlySpan<byte> data);

/// <summary>Decrypts the copy of an array element that is at an address in the game.</summary>
public delegate void ElementDecryptor(Span<byte> data, ulong address);

/// <summary>Turns bytes of the game into values.</summary>
public static unsafe class Element
{
    private const int MaximumElements = 0x1000000;

    public static T Value<T>(ReadOnlySpan<byte> data) where T : unmanaged
    {
        T value = default;
        var length = Math.Min(data.Length, sizeof(T));
        data[..length].CopyTo(new Span<byte>(&value, length));

        return value;
    }

    public static bool Bool(ReadOnlySpan<byte> data) => data[0] != 0;

    public static byte[] Bytes(ReadOnlySpan<byte> data) => data.ToArray();

    public static ulong Pointer(ReadOnlySpan<byte> data) => Layout.PointerSize == 4 ? Value<uint>(data) : Value<ulong>(data);

    public static T? Object<T>(ReadOnlySpan<byte> data) where T : UnrealObject, new() => UnrealObject.At<T>(Pointer(data));

    public static string String(ReadOnlySpan<byte> data) => new(Characters(data));

    /// <summary>A text whose characters are encrypted one by one.</summary>
    public static string DecryptedString(ReadOnlySpan<byte> data, Func<ulong, ulong, ulong> decrypt)
    {
        var characters = Characters(data);

        for (var position = 0; position < characters.Length; position++)
            characters[position] = unchecked((char)decrypt(characters[position], (ulong)position));

        return new string(characters);
    }

    private static Span<char> Characters(ReadOnlySpan<byte> data)
    {
        var (address, count) = ArrayHeader(data);
        var characters = new char[count];
        Memory.Read(address, MemoryMarshal.AsBytes(characters.AsSpan()));

        var length = Array.IndexOf(characters, '\0');

        return characters.AsSpan(0, length < 0 ? count : length);
    }

    /// <summary>Decrypts one member of an object, of which the data is a copy.</summary>
    public static void Decrypt(Span<byte> data, int offset, int size, ulong address, Func<ulong, ulong, ulong> decrypt)
    {
        if (offset + size > data.Length)
            return;

        var member = data.Slice(offset, size);
        var value = decrypt(Value<ulong>(member), address + (ulong)offset);

        new ReadOnlySpan<byte>(&value, size).CopyTo(member);
    }

    /// <summary>A struct the decryption script located, with its numbers decrypted one by one.</summary>
    public static T Located<T>(ulong address, int numberSize, Func<ulong, ulong, ulong>? decrypt) where T : unmanaged
    {
        T value = default;
        var data = new Span<byte>(&value, sizeof(T));
        Memory.Read(address, data);

        for (var offset = 0; decrypt is not null && offset < data.Length; offset += numberSize)
            Decrypt(data, offset, numberSize, address, decrypt);

        return value;
    }

    public static TArray<T> LocatedArray<T>(ulong address, int stride) where T : unmanaged
    {
        var data = new byte[Layout.PointerSize + 8];
        Memory.Read(address, data);

        return new(data, stride, sizeof(T), Value<T>);
    }

    public static ReadOnlySpan<byte> Part<T>(in T value, int offset, int size) where T : unmanaged
        => MemoryMarshal.CreateReadOnlySpan(ref Unsafe.As<T, byte>(ref Unsafe.AsRef(in value)), sizeof(T)).Slice(offset, size);

    public static T[] Fixed<T>(ReadOnlySpan<byte> data, int count, ElementReader<T> reader)
    {
        var size = data.Length / count;
        var values = new T[count];

        for (var index = 0; index < count; index++)
            values[index] = reader(data.Slice(index * size, size));

        return values;
    }

    internal static (ulong Address, int Count) ArrayHeader(ReadOnlySpan<byte> data)
    {
        var address = Pointer(data);
        var count = Value<int>(data[Layout.PointerSize..]);
        var capacity = Value<int>(data[(Layout.PointerSize + 4)..]);

        return address != 0 && count > 0 && count <= capacity && capacity <= MaximumElements ? (address, count) : (0, 0);
    }
}

/// <summary>An array in the game. The elements are read together when they are first needed.</summary>
public sealed class TArray<T> : IReadOnlyList<T>
{
    private readonly int stride;
    private readonly int elementSize;
    private readonly ElementReader<T> reader;
    private readonly ElementDecryptor? decryptor;
    private T[]? elements;

    public TArray(ReadOnlySpan<byte> data, int stride, int elementSize, ElementReader<T> reader, ElementDecryptor? decryptor = null)
    {
        (Address, Count) = Element.ArrayHeader(data);
        this.stride = stride;
        this.elementSize = elementSize;
        this.reader = reader;
        this.decryptor = decryptor;
    }

    public ulong Address { get; }

    public int Count { get; }

    public T this[int index] => index >= 0 && index < Count ? Elements[index] : throw new ArgumentOutOfRangeException(nameof(index));

    private T[] Elements
    {
        get
        {
            if (elements is not null)
                return elements;

            var data = new byte[(long)Count * stride];
            Memory.Read(Address, data);
            elements = new T[Count];

            for (var index = 0; index < Count; index++)
            {
                var element = data.AsSpan(index * stride, Math.Min(elementSize, stride));
                decryptor?.Invoke(element, Address + (ulong)((long)index * stride));
                elements[index] = reader(element);
            }

            return elements;
        }
    }

    public IEnumerator<T> GetEnumerator() => ((IEnumerable<T>)Elements).GetEnumerator();

    IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
}

internal static class SetReader
{
    private const int ElementsSize = 16;
    private const int FlagsOffset = 32;
    private const int FreeCountOffset = 52;
    private const int InlineWords = 4;

    public static List<(ulong Address, byte[] Data)> Read(ReadOnlySpan<byte> data, int stride)
    {
        var elements = new List<(ulong Address, byte[] Data)>();
        var (address, count) = Element.ArrayHeader(data);

        if (count == 0)
            return elements;

        var freeCount = Layout.CompactContainers ? 0 : Element.Value<int>(data[FreeCountOffset..]);

        if (freeCount < 0 || freeCount > count)
            return elements;

        var words = new uint[Math.Max((count + 31) / 32, InlineWords)];

        if (!Layout.CompactContainers)
        {
            var flags = Element.Value<ulong>(data[FlagsOffset..]);
            var target = MemoryMarshal.AsBytes(words.AsSpan());

            if (flags != 0)
                Memory.Read(flags, target);
            else
                data.Slice(ElementsSize, InlineWords * 4).CopyTo(target);
        }

        var bytes = new byte[(long)count * stride];
        Memory.Read(address, bytes);

        for (var index = 0; index < count; index++)
        {
            if (freeCount == 0 || (words[index / 32] >> index % 32 & 1) != 0)
                elements.Add((address + (ulong)((long)index * stride), bytes.AsSpan(index * stride, stride).ToArray()));
        }

        return elements;
    }
}

/// <summary>A map in the game, in the order of its elements.</summary>
public sealed class TMap<TKey, TValue> : IReadOnlyList<KeyValuePair<TKey, TValue>>
{
    private readonly List<KeyValuePair<TKey, TValue>> entries = [];

    public TMap(ReadOnlySpan<byte> data, int stride, int valueOffset, int keySize, int valueSize, ElementReader<TKey> keyReader, ElementReader<TValue> valueReader,
        ElementDecryptor? keyDecryptor = null, ElementDecryptor? valueDecryptor = null)
    {
        foreach (var (address, element) in SetReader.Read(data, stride))
        {
            keyDecryptor?.Invoke(element.AsSpan(0, keySize), address);
            valueDecryptor?.Invoke(element.AsSpan(valueOffset, valueSize), address + (ulong)valueOffset);
            entries.Add(new(keyReader(element.AsSpan(0, keySize)), valueReader(element.AsSpan(valueOffset, valueSize))));
        }
    }

    public int Count => entries.Count;

    public KeyValuePair<TKey, TValue> this[int index] => entries[index];

    public IEnumerator<KeyValuePair<TKey, TValue>> GetEnumerator() => entries.GetEnumerator();

    IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
}

public sealed class TSet<T> : IReadOnlyList<T>
{
    private readonly List<T> entries = [];

    public TSet(ReadOnlySpan<byte> data, int stride, int elementSize, ElementReader<T> reader, ElementDecryptor? decryptor = null)
    {
        foreach (var (address, element) in SetReader.Read(data, stride))
        {
            decryptor?.Invoke(element.AsSpan(0, elementSize), address);
            entries.Add(reader(element.AsSpan(0, elementSize)));
        }
    }

    public int Count => entries.Count;

    public T this[int index] => entries[index];

    public IEnumerator<T> GetEnumerator() => entries.GetEnumerator();

    IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
}

/// <summary>An index into the name table. In the MDK, <c>Runtime.NameText</c> turns it into text.</summary>
[StructLayout(LayoutKind.Explicit, Size = Layout.NameSize, Pack = 1)]
public struct FName
{
    [FieldOffset(0)]
    private byte first;

    public readonly uint ComparisonIndex => Part(Layout.NameComparisonIndexOffset);

    public readonly int Number => (int)Part(Layout.NameNumberOffset);

    public readonly uint DisplayIndex => Part(Layout.NameDisplayIndexOffset < 0 ? Layout.NameComparisonIndexOffset : Layout.NameDisplayIndexOffset);

    private readonly uint Part(int offset) => offset < 0 || offset + 4 > Layout.NameSize ? 0 : Element.Value<uint>(Element.Part(in this, offset, 4));
}

[StructLayout(LayoutKind.Explicit, Size = 8, Pack = 1)]
public struct TWeakObjectPtr
{
    [FieldOffset(0)]
    public int Index;

    [FieldOffset(4)]
    public int SerialNumber;
}
