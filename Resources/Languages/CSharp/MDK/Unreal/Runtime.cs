using System.Collections.Concurrent;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;

namespace Unreal;

/// <summary>Reads the engine's object array and name table.</summary>
public sealed class Runtime
{
    private const int MaximumNameLength = 4095;
    private const int LegacyNameLength = 1024;
    private const uint LegacyElementsPerChunk = 0x4000;
    private const int MaximumDepth = 256;
    private const int NameBufferSize = 16;

    private readonly ConcurrentDictionary<uint, string> names = new();
    private readonly ulong objectArray;
    private readonly ulong objects;
    private readonly ulong namePool;

    /// <exception cref="InvalidOperationException">Nothing is attached, or GObjects or GNames can't be read.</exception>
    public Runtime()
    {
        var objectsModule = Memory.ModuleBase(Layout.GObjectsModule);
        var namesModule = Memory.ModuleBase(Layout.GNamesModule);

        if (objectsModule != 0 && namesModule != 0 && Layout.GObjectsRva != 0 && Layout.GNamesRva != 0)
        {
            var objectsLocation = objectsModule + Layout.GObjectsRva;
            var namesLocation = namesModule + Layout.GNamesRva;

            Decryption.Initialize();

            objectArray = Decryption.GObjectsAddress(objectsLocation, objectsLocation);
            namePool = Decryption.GNamesAddress(namesLocation, namesLocation);

            var list = At(objectArray, Layout.ObjectsOffset);
            objects = Layout.ObjectsInlineChunks ? list : Decryption.GObjectsObjects(ReadPointer(list) ^ Layout.PointerXorKey, list);
        }

        if (objects == 0 || ObjectCount == 0)
            throw new InvalidOperationException("GObjects and GNames couldn't be read");
    }

    public int ObjectCount
    {
        get
        {
            var address = At(objectArray, Layout.NumElementsOffset);

            return Math.Max(unchecked((int)Decryption.GObjectsNumElements(Memory.Read<uint>(address), address)), 0);
        }
    }

    /// <summary>Every object that exists, read in large blocks.</summary>
    public IEnumerable<UnrealObject> Objects
    {
        get
        {
            var count = ObjectCount;

            if (Decryption.HasItemAddressHook)
            {
                for (var index = 0; index < count; index++)
                {
                    if (ItemObject(index) is { } found)
                        yield return found;
                }

                yield break;
            }

            var perChunk = Layout.ObjectsChunked ? Layout.ElementsPerChunk : count;

            for (var first = 0; first < count; first += perChunk)
            {
                var start = Layout.ObjectsChunked ? Chunk(first / perChunk) : objects;

                if (start == 0)
                    continue;

                var items = new byte[(long)Math.Min(perChunk, count - first) * Layout.ItemStride];
                var firstItem = start + (Layout.ObjectsChunked ? Layout.ChunkPadding : 0);
                Memory.Read(firstItem, items);

                for (var offset = 0; offset < items.Length; offset += Layout.ItemStride)
                {
                    var address = Decryption.GObjectsItem(DecodeItem(items.AsSpan(offset, Layout.ItemStride)), firstItem + (ulong)offset);

                    if (UnrealObject.At<UnrealObject>(address) is { } found)
                        yield return found;
                }
            }
        }
    }

    /// <summary>The object at an index of GObjects, null for free slots.</summary>
    public UnrealObject? ObjectAt(int index) => index < 0 || index >= ObjectCount ? null : ItemObject(index);

    /// <summary>The text of a name table entry.</summary>
	public string ResolveName(uint index) => names.GetOrAdd(index, static (key, runtime) => runtime.ReadName(key), this);

	private string ReadName(uint index)
	{
		var resolved = Decryption.HasResolveHook ? System.Text.Encoding.UTF8.GetString(Decryption.GNamesResolve(index)) : "";

		if (resolved.Length > 0)
			return resolved;

		return Layout.NamePoolKind == "pool" ? ReadPoolEntry(index) : ReadLegacyEntry(index);
	}

	public string NameText(FName name)
    {
        Span<byte> data = stackalloc byte[NameBufferSize];
        data.Clear();
        Element.Part(in name, 0, Layout.NameSize).CopyTo(data);

        if (Decryption.DecryptsNamesLate)
            Element.Decrypt(data, 0, 8, 0, Decryption.FNameRecord);

        return NameText(data);
    }

    private string NameText(ReadOnlySpan<byte> data)
    {
        var usesDisplayIndex = Layout.NamePoolKind != "pool" && Layout.CasePreservingName && Layout.NameDisplayIndexOffset >= 0;
        var text = ResolveName(NamePart(data, usesDisplayIndex ? Layout.NameDisplayIndexOffset : Layout.NameComparisonIndexOffset));
        var number = (int)NamePart(data, Layout.NameNumberOffset);

        return number > 0 ? $"{text}_{number - 1}" : text;
    }

    private static uint NamePart(ReadOnlySpan<byte> data, int offset) => offset < 0 ? 0 : Element.Value<uint>(data[offset..]);

    public UnrealObject? ClassOf(UnrealObject? target) => PointerIn(target, Layout.ObjectClassOffset, Decryption.UObjectClassPrivate);

    public UnrealObject? OuterOf(UnrealObject? target) => PointerIn(target, Layout.ObjectOuterOffset, Decryption.UObjectOuterPrivate);

    public UnrealObject? SuperOf(UnrealObject? structure) => PointerIn(structure, Layout.StructSuperOffset, Decryption.UStructSuperStruct);

    public string NameOf(UnrealObject? target)
    {
        if (target is null)
            return "None";

        var address = At(target.Address, Layout.ObjectNameOffset);
        Span<byte> data = stackalloc byte[NameBufferSize];
        data.Clear();
        Memory.Read(address, data[..Layout.NameSize]);
        Element.Decrypt(data, 0, 8, address, Decryption.UObjectNamePrivate);

        return NameText(data);
    }

    /// <summary>The path of an object, such as <c>/Script/Engine.Actor</c>.</summary>
    public string PathOf(UnrealObject? target)
    {
        var parts = new List<string> { NameOf(target) };

        for (var outer = OuterOf(target); outer is not null && parts.Count <= MaximumDepth; outer = OuterOf(outer))
            parts.Add(NameOf(outer));

        parts.Reverse();

        return string.Join('.', parts);
    }

    /// <summary>The class and path of an object, such as <c>World /Game/Maps/Entry.Entry</c>.</summary>
    public string FullNameOf(UnrealObject? target) => target is null ? "None" : $"{NameOf(ClassOf(target))} {PathOf(target)}";

    /// <summary>Whether an object is of a class, given by its engine name (Actor for AActor), or of a class derived from it.</summary>
    public bool IsA(UnrealObject? target, string className)
    {
        var current = ClassOf(target);

        for (var depth = 0; current is not null && depth < MaximumDepth; depth++)
        {
            if (NameOf(current).Equals(className, StringComparison.OrdinalIgnoreCase))
                return true;

            current = SuperOf(current);
        }

        return false;
    }

    /// <summary>The object as another class, or null if it isn't one.</summary>
    public T? As<T>(UnrealObject? target) where T : UnrealObject, new() => target is not null && IsA(target, ClassName<T>()) ? target.Cast<T>() : null;

    public UnrealObject? FindObject(string path)
    {
        var name = path[(path.LastIndexOf('.') + 1)..];

        return Objects.FirstOrDefault(candidate => NameOf(candidate).Equals(name, StringComparison.OrdinalIgnoreCase) && PathOf(candidate).Equals(path, StringComparison.OrdinalIgnoreCase));
    }

    /// <summary>Every object of a class, derived classes and class defaults included.</summary>
    public IEnumerable<T> FindObjects<T>() where T : UnrealObject, new() => Objects.Select(As<T>).OfType<T>();

    public T? WeakObject<T>(TWeakObjectPtr pointer) where T : UnrealObject, new() => ObjectAt(pointer.Index)?.Cast<T>();

    public UnrealObject? FindEngine() => Global(Layout.GEngineModule, Layout.GEngineRva, Decryption.GEngine) ?? Objects.FirstOrDefault(candidate => IsA(candidate, "Engine") && !IsDefaultObject(candidate));

    /// <summary>The world the game is in: from GWorld if it is known, otherwise searched for in the objects.</summary>
    public UnrealObject? FindWorld()
    {
        if ((Global(Layout.GWorldModule, Layout.GWorldRva, Decryption.GWorld) ?? WorldFromManagers()) is { } known)
            return known;

        UnrealObject? fallback = null;

        foreach (var world in Objects)
        {
            if (!NameOf(ClassOf(world)).Equals("World", StringComparison.OrdinalIgnoreCase) || IsDefaultObject(world))
                continue;

            if (Layout.WorldLevelCollectionsOffset < 0)
                return world;

            var collections = At(world.Address, Layout.WorldLevelCollectionsOffset);

            if (ReadPointer(collections) != 0 && Memory.Read<int>(collections + (ulong)Layout.PointerSize) is > 0 and <= 64)
                return world;

            fallback ??= world;
        }

        return fallback;
    }

    private static ulong At(ulong address, int offset) => address + (ulong)(long)offset;

    private static ulong ReadPointer(ulong address) => Layout.PointerSize == 4 ? Memory.Read<uint>(address) : Memory.Read<ulong>(address);

    private static ulong ReadEncrypted(ulong address, Func<ulong, ulong, ulong> decrypt) => decrypt(ReadPointer(address), address);

    private static string ClassName<T>() where T : UnrealObject
    {
        var path = typeof(T).GetCustomAttribute<UnrealType>()?.Path ?? "";

        return path[(path.LastIndexOf('.') + 1)..];
    }

    private static UnrealObject? PointerIn(UnrealObject? target, int offset, Func<ulong, ulong, ulong> decrypt) => target is null ? null : UnrealObject.At<UnrealObject>(ReadEncrypted(At(target.Address, offset), decrypt));

    private static UnrealObject? Global(string module, ulong rva, Func<ulong, ulong, ulong> decrypt)
    {
        var address = rva == 0 ? 0 : Memory.ModuleBase(module);

        return address == 0 ? null : UnrealObject.At<UnrealObject>(ReadEncrypted(address + rva, decrypt));
    }

    private bool IsDefaultObject(UnrealObject target) => NameOf(target).StartsWith("Default__", StringComparison.OrdinalIgnoreCase);

    private ulong Chunk(int index) => ReadEncrypted(objects + (ulong)((long)index * Layout.PointerSize), Decryption.GObjectsChunk);

    private ulong DefaultItem(int index)
    {
        if (!Layout.ObjectsChunked)
            return objects + (ulong)((long)index * Layout.ItemStride);

        var chunk = Chunk(index / Layout.ElementsPerChunk);

        return chunk == 0 ? 0 : chunk + Layout.ChunkPadding + (ulong)((long)(index % Layout.ElementsPerChunk) * Layout.ItemStride);
    }

    private UnrealObject? ItemObject(int index)
    {
        var item = Decryption.GObjectsItemAddress(DefaultItem(index), (ulong)index);

        if (item == 0)
            return null;

        var data = new byte[Layout.ItemStride];
        Memory.Read(item, data);

        return UnrealObject.At<UnrealObject>(Decryption.GObjectsItem(DecodeItem(data), item));
    }

    private static ulong DecodeItem(ReadOnlySpan<byte> item)
    {
        if (!Layout.ObjectsPackedItems)
            return Element.Pointer(item[Layout.ObjectPointerOffset..]);

        var flags = Element.Value<ulong>(item);
        var low = Element.Value<uint>(item[8..]);

        return (flags >> 32 & 0x1FFF) << 35 | (ulong)low << 3;
    }

    private static string DecodeText(ReadOnlySpan<byte> bytes, bool isWide, bool stopsAtZero)
    {
        var text = isWide ? new string(MemoryMarshal.Cast<byte, char>(bytes)) : Encoding.UTF8.GetString(stopsAtZero && bytes.IndexOf((byte)0) is >= 0 and var end ? bytes[..end] : bytes);
        var length = stopsAtZero ? text.IndexOf('\0') : -1;

        return length < 0 ? text : text[..length];
    }

    private static byte[] DecryptName(byte[] bytes, bool isWide, uint index)
    {
        if (Decryption.HasCharacterHook)
        {
            var size = isWide ? 2 : 1;
            var length = bytes.Length / size;

            for (var position = 0; position < length; position++)
            {
                var character = bytes.AsSpan(position * size, size);
                var decrypted = Decryption.FNameCharacter(isWide ? Element.Value<ushort>(character) : character[0], (ulong)position, (ulong)length, isWide);

                character[0] = unchecked((byte)decrypted);

                if (isWide)
                    character[1] = unchecked((byte)(decrypted >> 8));
            }
        }

        return Decryption.FNameEntry(bytes, index);
    }

    private string ReadPoolEntry(uint index)
    {
        var block = ReadEncrypted(At(namePool, Layout.BlocksOffset) + (ulong)Layout.PointerSize * (index >> Layout.BlockBits), Decryption.GNamesBlock);
        var slot = index & (1u << Layout.BlockBits) - 1;
        var defaultEntry = block == 0 ? 0 : At(block + (ulong)slot * (ulong)Layout.EntryStride, Layout.EntryHeaderOffset);
        var entry = Decryption.GNamesEntryAddress(defaultEntry, index);

        if (entry == 0)
            return "";

        var header = unchecked((ushort)Decryption.FNameHeader(Memory.Read<ushort>(entry), entry));
        var isWide = (header & 1) != 0;
        var length = header >> Layout.LengthShift;

        if (length > MaximumNameLength)
            return "";

        var bytes = new byte[length * (isWide ? 2 : 1)];
        Memory.Read(entry + 2, bytes);

        return DecodeText(DecryptName(bytes, isWide, index), isWide, false);
    }

    private string ReadLegacyEntry(uint index)
    {
        var array = At(namePool, Layout.LegacyChunksOffset);
        ulong entries = 0;
        ulong defaultEntry = 0;
        var slot = index;

        if (Layout.NamePoolKind == "legacy-offsets")
        {
            defaultEntry = OffsetPoolEntry(array, index);
        }
        else if (Layout.NamePoolKind == "legacy-flat")
        {
            entries = ReadEncrypted(array, Decryption.GNamesBlock);
        }
        else
        {
            var table = Layout.NamePoolKind == "legacy-chunk-table" ? ReadEncrypted(array, Decryption.GNamesBlock) : array;
            entries = table == 0 ? 0 : ReadEncrypted(table + (ulong)Layout.PointerSize * (index / LegacyElementsPerChunk), Decryption.GNamesBlock);
            slot = index % LegacyElementsPerChunk;
        }

        if (entries != 0)
            defaultEntry = ReadEncrypted(entries + (ulong)Layout.PointerSize * slot, Decryption.GNamesEntry);

        var entry = Decryption.GNamesEntryAddress(defaultEntry, index);

        if (entry == 0)
            return "";

        var bytes = new byte[LegacyNameLength];
        Memory.Read(At(entry, Layout.LegacyNameOffset), bytes);

        return DecodeText(DecryptName(bytes, false, index), false, true);
    }

    private ulong OffsetPoolEntry(ulong poolPointerAddress, uint index)
    {
        var poolBase = ReadEncrypted(poolPointerAddress, Decryption.GNamesBlock);
        var poolSize = Memory.Read<uint>(poolPointerAddress + (ulong)Layout.PointerSize);
        var offset = index;

        if (index < (uint)Layout.LegacyHardcodedNames)
        {
            var hardcodedOffsets = namePool - 4 * (ulong)Layout.LegacyHardcodedNames;
            offset = Memory.Read<uint>(hardcodedOffsets + 4 * (ulong)index);
        }

        if (poolBase == 0 || offset == 0 || offset % 4 != 0 || offset > poolSize)
            return 0;

        return poolBase + offset;
    }

    private UnrealObject? WorldFromManagers()
    {
        const ulong pointerMask = 0x0000_FFFF_FFFF_FFFF;
        var module = Layout.WorldSignificanceManagersRva == 0 ? 0 : Memory.ModuleBase(Layout.WorldSignificanceManagersModule);

        if (module == 0)
            return null;

        var map = module + Layout.WorldSignificanceManagersRva;
        var elements = ReadPointer(map);
        var count = Math.Clamp(Memory.Read<int>(map + 8), 0, 4096);
        var secondaryFlags = ReadPointer(map + 0x20);
        var flags = secondaryFlags != 0 ? secondaryFlags : map + 0x10;

        if (elements == 0)
            return null;

        foreach (var valueOffset in new ulong[] { 8, 16 })
        {
            for (var index = 0; index < count; index++)
            {
                if ((Memory.Read<uint>(flags + (ulong)(index / 32 * 4)) >> index % 32 & 1) == 0)
                    continue;

                var manager = Memory.Read<ulong>(elements + (ulong)index * (valueOffset + 16) + valueOffset) & pointerMask;
                var world = OuterOf(UnrealObject.At<UnrealObject>(manager));

                if (IsA(world, "World"))
                    return world;
            }
        }

        return null;
    }
}
