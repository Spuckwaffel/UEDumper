#include "Core/Export/BasicType.hpp"

#include "Core/Layout/MemberOffsets.hpp"

#include <algorithm>
#include <format>
#include <string_view>
#include <utility>
#include <vector>

namespace BasicType
{
	int TextSize(const Reflection::Database& database)
	{
		constexpr int defaultTextSize = 0x18;

		const auto* text = database.FindType("FText");

		if (!text || !text->structure)
			return defaultTextSize;

		return text->structure->size;
	}

	int LazyObjectPtrSize(const Reflection::Database& database)
	{
		constexpr int taggedLazyObjectPtrSize = 0x1C;

		for (const auto& package : database.Packages())
		{
			for (const auto* structure : package.combinedStructsAndClasses)
			{
				for (const auto& member : structure->definedMembers)
				{
					if (member.type.name == "TLazyObjectPtr" && !member.missed)
						return member.size / std::max(member.arrayDim, 1);
				}
			}
		}

		return taggedLazyObjectPtrSize;
	}

	int SoftObjectPtrSize(const Reflection::Database& database)
	{
		constexpr int pathSoftObjectPtrSize = 0x28;

		for (const auto& package : database.Packages())
		{
			for (const auto* structure : package.combinedStructsAndClasses)
			{
				for (const auto& member : structure->definedMembers)
				{
					const bool isSoftPointer = member.type.name == "TSoftObjectPtr" || member.type.name == "TSoftClassPtr";

					if (isSoftPointer && !member.missed)
						return member.size / std::max(member.arrayDim, 1);
				}
			}
		}

		return pathSoftObjectPtrSize;
	}

	std::vector<DefinedStruct> Definitions(const EngineConfig& config, const bool withRuntime, const int textSize, const int lazyObjectPtrSize, const int softObjectPtrSize, const bool compactContainers)
	{
		constexpr int untaggedLazyObjectPtrSize = 0x18;
		constexpr int stringSoftObjectPtrSize = 0x20;

		std::vector<DefinedStruct> definedStructs;

		DefinedStruct definedStruct;
		definedStruct.name = "TArray";
		definedStruct.definition =
			R"(
template <class T = char>
struct TArray
{
    friend struct FString;

public:
    inline TArray()
    {
        Data = nullptr;
        Count = Max = 0;
    };

    inline int Num() const
    {
        return Count;
    };

    inline T& operator[](int i)
    {
        return Data[i];
    };

    inline const T& operator[](int i) const
    {
        return Data[i];
    };

    inline bool IsValidIndex(int i) const
    {
        return i < Num();
    }

    inline int Slack() const
    {
        return Max - Count;
    }

    inline bool RemoveSingle(const int Index)
    {
        if (Index < Count)
        {
            if (Index != Count - 1)
                Data[Index] = Data[Count - 1];

            --Count;

            return true;
        }
        return false;
    }

    inline void RemoveAt(int Index, int Length = 1)
    {
        for (; Length != 0; --Length)
        {
            if (!RemoveSingle(Index++))
                break;
        }
    }

public:
    T* Data;
    int32_t Count;
    int32_t Max;
};
)";
		definedStructs.push_back(definedStruct);

		definedStruct.name = "FString";
		definedStruct.definition =
			R"(
#ifdef _WIN32
using FStringChar = wchar_t;
#else
using FStringChar = char16_t;
#endif

struct FString : public TArray<FStringChar>
{
    inline FString() {};

    FString(const FStringChar* other)
    {
        int32_t length = 0;

        while (other[length])
            length++;

        Max = Count = length ? length + 1 : 0;

        if (Count)
        {
            Data = const_cast<FStringChar*>(other);
        }
    };

    inline bool IsValid() const
    {
        return Data != nullptr;
    }

    inline const FStringChar* c_str() const
    {
        return Data;
    }

    std::string ToString() const
    {
        std::string text;

        for (int32_t index = 0; Data && index < Count && Data[index]; index++)
        {
            uint32_t codePoint = static_cast<uint16_t>(Data[index]);

            const bool isSurrogatePair = codePoint >= 0xD800 && codePoint < 0xDC00 && index + 1 < Count && static_cast<uint16_t>(Data[index + 1]) >= 0xDC00 &&
                                         static_cast<uint16_t>(Data[index + 1]) < 0xE000;

            if (isSurrogatePair)
                codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (static_cast<uint16_t>(Data[++index]) - 0xDC00);

            if (codePoint < 0x80)
            {
                text += static_cast<char>(codePoint);
            }
            else if (codePoint < 0x800)
            {
                text += static_cast<char>(0xC0 | (codePoint >> 6));
                text += static_cast<char>(0x80 | (codePoint & 0x3F));
            }
            else if (codePoint < 0x10000)
            {
                text += static_cast<char>(0xE0 | (codePoint >> 12));
                text += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
                text += static_cast<char>(0x80 | (codePoint & 0x3F));
            }
            else
            {
                text += static_cast<char>(0xF0 | (codePoint >> 18));
                text += static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F));
                text += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
                text += static_cast<char>(0x80 | (codePoint & 0x3F));
            }
        }

        return text;
    }
};
)";
		definedStructs.push_back(definedStruct);

		definedStruct.name = "FName";
		definedStruct.definition =
			R"(
typedef uint32_t FNameEntryId;

struct FName
{)";

		const auto nameOffsets = MemberOffsets::Compute(config).name;

		std::vector<std::pair<int, std::string_view>> nameFields{
			{ nameOffsets.comparisonIndex, R"(
    /** Index into the Names array (used to find String portion of the string/number pair used for comparison) */
    FNameEntryId ComparisonIndex = 0;
)" },
			{ nameOffsets.number, R"(
    /** Number portion of the string/number pair (stored internally as 1 more than actual, so zero'd memory will be the default, no-instance case) */
    uint32_t Number = 0;
)" },
			{ nameOffsets.displayIndex, R"(
    /** Index into the Names array (used to find String portion of the string/number pair used for display) */
    FNameEntryId DisplayIndex = 0;
)" },
		};

		std::erase_if(nameFields, [](const auto& nameField) { return nameField.first < 0; });

		std::ranges::sort(nameFields);

		for (const auto& [offset, field] : nameFields)
			definedStruct.definition += field;

		if (withRuntime)
		{
			definedStruct.definition +=
				R"(
    std::string ToString() const;
)";
		}

		definedStruct.definition +=
			R"(
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "FScriptInterface";
		definedStruct.definition =
			R"(
class FScriptInterface
{
private:
    uint64_t* ObjectPointer;
    void* InterfacePointer;

public:
    inline uint64_t* GetObjectPointer() const
    {
        return ObjectPointer;
    }

    inline uint64_t*& GetObjectRef()
    {
        return ObjectPointer;
    }

    inline void* GetInterface() const
    {
        return ObjectPointer != nullptr ? InterfacePointer : nullptr;
    }
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "TScriptInterface";
		definedStruct.definition =
			R"(
template<class InterfaceType>
class TScriptInterface : public FScriptInterface
{
public:
    inline InterfaceType* operator->() const
    {
        return (InterfaceType*)GetInterface();
    }

    inline InterfaceType& operator*() const
    {
        return *((InterfaceType*)GetInterface());
    }

    inline operator bool() const
    {
        return GetInterface() != nullptr;
    }
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "TEnumAsByte";
		definedStruct.definition =
			R"(
template<class TEnum>
class TEnumAsByte
{
public:
    inline TEnumAsByte()
    {
    }

    inline TEnumAsByte(TEnum _value)
        : value(static_cast<uint8_t>(_value))
    {
    }

    explicit inline TEnumAsByte(int32_t _value)
        : value(static_cast<uint8_t>(_value))
    {
    }

    explicit inline TEnumAsByte(uint8_t _value)
        : value(_value)
    {
    }

    inline operator TEnum() const
    {
        return (TEnum)value;
    }

    inline TEnum GetValue() const
    {
        return (TEnum)value;
    }

private:
    uint8_t value;
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "FWeakObjectPtr";
		definedStruct.definition =
			R"(
class FWeakObjectPtr
{
public:
	int32_t ObjectIndex;
	int32_t ObjectSerialNumber;
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "TWeakObjectPtr";
		definedStruct.definition =
			R"(
template<typename UEType>
class TWeakObjectPtr : public FWeakObjectPtr
{
public:
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "TPersistentObjectPtr";
		definedStruct.definition =
			R"(
template<typename TObjectID>
class TPersistentObjectPtr
{
public:
	FWeakObjectPtr WeakPtr;
	int32_t TagAtLastTest;
	TObjectID ObjectID;
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "FUniqueObjectGuid";
		definedStruct.definition =
			R"(
class FUniqueObjectGuid final
{
public:
	uint32_t A;
	uint32_t B;
	uint32_t C;
	uint32_t D;
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "TLazyObjectPtr";
		definedStruct.definition = lazyObjectPtrSize == untaggedLazyObjectPtrSize ?
																				  R"(
template<typename UEType>
class TLazyObjectPtr
{
public:
	FWeakObjectPtr WeakPtr;
	FUniqueObjectGuid ObjectID;
};
)"
																				  :
																				  R"(
template<typename UEType>
class TLazyObjectPtr : public TPersistentObjectPtr<FUniqueObjectGuid>
{
public:
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "FSoftObjectPath_";
		definedStruct.definition = softObjectPtrSize == stringSoftObjectPtrSize ?
																				R"(
struct FSoftObjectPath_
{
public:
	FString AssetLongPathname;
};
)"
																				:
																				R"(
struct FSoftObjectPath_
{
public:
	FName AssetPathName;
	FString SubPathString;
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "FSoftObjectPtr";
		definedStruct.definition =
			R"(
class FSoftObjectPtr : public TPersistentObjectPtr<FSoftObjectPath_>
{
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "TSoftObjectPtr";
		definedStruct.definition =
			R"(
template<typename UEType>
class TSoftObjectPtr : public FSoftObjectPtr
{
public:
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "TSoftClassPtr";
		definedStruct.definition =
			R"(
template<typename UEType>
class TSoftClassPtr : public FSoftObjectPtr
{
public:
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "TPair";
		definedStruct.definition =
			R"(
template <typename KeyType, typename ValueType>
class TPair
{
public:
	KeyType First;
    ValueType Second;
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "TUniquePtr";
		definedStruct.definition =
			R"(
template <typename PtrType>
class TUniquePtr
{
public:
	PtrType* Ptr = nullptr;
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "FScriptMulticastDelegate";
		definedStruct.definition =
			R"(
struct FScriptMulticastDelegate
{
    char UnknownData[16];
    char b : 1;
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "FTextData";
		definedStruct.definition =
			R"(
class FTextData {
public:
    char pad_0x0000[0x28];  //0x0000
    char16_t* Name;         //0x0028
    int32_t Length;         //0x0030

};
)";

		definedStructs.push_back(definedStruct);

		constexpr int textDataPointerSize = 8;

		definedStruct.name = "FText";
		definedStruct.definition = textSize > textDataPointerSize ? std::format(R"(
struct FText
{{
    FTextData* Data;
    char UnknownData[0x{:X}];
}};
)",
																		textSize - textDataPointerSize)
																  :
																  R"(
struct FText
{
    FTextData* Data;
};
)";

		definedStructs.push_back(definedStruct);

		definedStruct.name = "TSetElement";
		definedStruct.definition =
			R"(
template<typename ElementType>
class TSetElement
{
public:
    ElementType                                                Value;                                                   // 0x0000(0x0000)
    int32_t                                                    HashNextId;                                              // 0x0000(0x0000)
    int32_t                                                    HashIndex;                                               // 0x0000(0x0000)
};
)";
		definedStructs.push_back(definedStruct);

		definedStruct.name = "TMap";
		definedStruct.definition = compactContainers ? R"(
template<typename Key, typename Value>
class TMap
{
public:
	TArray<TPair<Key, Value>>                                  Data;                                                    // 0x0000(0x0010)
};
)"
													 :
													 R"(
template<typename Key, typename Value>
class TMap
{
public:
	TArray<TSetElement<TPair<Key, Value>>>                     Data;                                                    // 0x0000(0x0000)
private:
	uint8_t                                                    UnknownData01[0x04];                                     // 0x0000(0x0000)
	uint8_t                                                    UnknownData02[0x04];                                     // 0x0000(0x0000)
	uint8_t                                                    UnknownData03[0x08];                                     // 0x0000(0x0000)
	uint8_t                                                    UnknownData04[0x08];                                     // 0x0000(0x0000)
	uint8_t                                                    UnknownData_MayBeSize[0x04];                             // 0x0000(0x0000)
	uint8_t                                                    UnknownData_MayBeFlag[0x04];                             // 0x0000(0x0000)
	uint8_t                                                    UnknownData05[0x08];                                     // 0x0000(0x0000)
	uint8_t                                                    UnknownData06[0x08];                                     // 0x0000(0x0000)
	uint8_t                                                    UnknownData07[0x08];                                     // 0x0000(0x0000)
	uint8_t                                                    UnknownData_MayBeSize02[0x04];                           // 0x0000(0x0000)
	uint8_t                                                    UnknownData08[0x04];                                     // 0x0000(0x0000)
};
)";
		definedStructs.push_back(definedStruct);

		definedStruct.name = "TSet";
		definedStruct.definition = compactContainers ? R"(
template<typename ElementType>
class TSet
{
public:
	TArray<ElementType>                                        Data;                                                    // 0x0000(0x0010)
};
)"
													 :
													 R"(
template<typename ElementType>
class TSet
{
public:
	TArray<TSetElement<ElementType>>                           Data;                                                    // 0x0000(0x0010)
private:
	uint8_t                                                    UnknownData01[0x40];                                     // 0x0010(0x0040)
};
)";
		definedStructs.push_back(definedStruct);

		definedStruct.name = "FDelegateProperty";
		definedStruct.definition =
			R"(
struct FDelegateProperty
{
    FWeakObjectPtr Object;
    FName FunctionName;
};
)";
		definedStructs.push_back(definedStruct);

		definedStruct.name = "FMulticastInlineDelegate";
		definedStruct.definition =
			R"(
struct FMulticastInlineDelegate
{
    TArray<FDelegateProperty> InvocationList;
};
)";
		definedStructs.push_back(definedStruct);

		definedStruct.name = "TDelegate";
		definedStruct.definition =
			R"(
template<typename FunctionSignature>
struct TDelegate;

template<typename ReturnType, typename... ParameterTypes>
struct TDelegate<ReturnType(ParameterTypes...)> : public FDelegateProperty
{
};
)";
		definedStructs.push_back(definedStruct);

		definedStruct.name = "TMulticastInlineDelegate";
		definedStruct.definition =
			R"(
template<typename FunctionSignature>
struct TMulticastInlineDelegate;

template<typename ReturnType, typename... ParameterTypes>
struct TMulticastInlineDelegate<ReturnType(ParameterTypes...)> : public FMulticastInlineDelegate
{
};
)";
		definedStructs.push_back(definedStruct);

		definedStruct.name = "FMulticastSparseDelegate";
		definedStruct.definition =
			R"(
struct FMulticastSparseDelegate
{
    uint8_t UnknownData;
};
)";
		definedStructs.push_back(definedStruct);

		definedStruct.name = "FFieldPath";
		definedStruct.definition =
			R"(
struct FFieldPath
{
    void* ResolvedField;
    FWeakObjectPtr ResolvedOwner;
    TArray<FName> Path;
};
)";
		definedStructs.push_back(definedStruct);

		definedStruct.name = "FStructBaseChain";
		definedStruct.definition =
			R"(
struct FStructBaseChain
{
    FStructBaseChain** StructBaseChainArray;
    int32_t NumStructBasesInChainMinusOne;
};
)";
		definedStructs.push_back(definedStruct);

		definedStruct.name = "EObjectFlags";

		definedStruct.definition =
			R"(
enum class EObjectFlags : uint32_t
{
	// Do not add new flags unless they truly belong here. There are alternatives.
	// if you change any the bit of any of the RF_Load flags, then you will need legacy serialization
	RF_NoFlags = 0x00000000,	///< No flags, used to avoid a cast

	// This first group of flags mostly has to do with what kind of object it is. Other than transient, these are the persistent object flags.
	// The garbage collector also tends to look at these.
	RF_Public = 0x00000001,	///< Object is visible outside its package.
	RF_Standalone = 0x00000002,	///< Keep object around for editing even if unreferenced.
	RF_MarkAsNative = 0x00000004,	///< Object (UField) will be marked as native on construction (DO NOT USE THIS FLAG in HasAnyFlags() etc)
	RF_Transactional = 0x00000008,	///< Object is transactional.
	RF_ClassDefaultObject = 0x00000010,	///< This object is its class's default object
	RF_ArchetypeObject = 0x00000020,	///< This object is a template for another object - treat like a class default object
	RF_Transient = 0x00000040,	///< Don't save object.

	// This group of flags is primarily concerned with garbage collection.
	RF_MarkAsRootSet = 0x00000080,	///< Object will be marked as root set on construction and not be garbage collected, even if unreferenced (DO NOT USE THIS FLAG in HasAnyFlags() etc)
	RF_TagGarbageTemp = 0x00000100,	///< This is a temp user flag for various utilities that need to use the garbage collector. The garbage collector itself does not interpret it.

	// The group of flags tracks the stages of the lifetime of a uobject
	RF_NeedInitialization = 0x00000200,	///< This object has not completed its initialization process. Cleared when ~FObjectInitializer completes
	RF_NeedLoad = 0x00000400,	///< During load, indicates object needs loading.
	RF_KeepForCooker = 0x00000800,	///< Keep this object during garbage collection because it's still being used by the cooker
	RF_NeedPostLoad = 0x00001000,	///< Object needs to be postloaded.
	RF_NeedPostLoadSubobjects = 0x00002000,	///< During load, indicates that the object still needs to instance subobjects and fixup serialized component references
	RF_NewerVersionExists = 0x00004000,	///< Object has been consigned to oblivion due to its owner package being reloaded, and a newer version currently exists
	RF_BeginDestroyed = 0x00008000,	///< BeginDestroy has been called on the object.
	RF_FinishDestroyed = 0x00010000,	///< FinishDestroy has been called on the object.

	// Misc. Flags
	RF_BeingRegenerated = 0x00020000,	///< Flagged on UObjects that are used to create UClasses (e.g. Blueprints) while they are regenerating their UClass on load (See FLinkerLoad::CreateExport())
	RF_DefaultSubObject = 0x00040000,	///< Flagged on subobjects that are defaults
	RF_WasLoaded = 0x00080000,	///< Flagged on UObjects that were loaded
	RF_TextExportTransient = 0x00100000,	///< Do not export object to text form (e.g. copy/paste). Generally used for sub-objects that can be regenerated from data in their parent object.
	RF_LoadCompleted = 0x00200000,	///< Object has been completely serialized by linkerload at least once. DO NOT USE THIS FLAG, It should be replaced with RF_WasLoaded.
	RF_InheritableComponentTemplate = 0x00400000, ///< Archetype of the object can be in its super class
	RF_DuplicateTransient = 0x00800000, ///< Object should not be included in any type of duplication (copy/paste, binary duplication, etc.)
	RF_StrongRefOnFrame = 0x01000000,	///< References to this object from persistent function frame are handled as strong ones.
	RF_NonPIEDuplicateTransient = 0x02000000,  ///< Object should not be included for duplication unless it's being duplicated for a PIE session
	RF_Dynamic = 0x04000000, // Field Only. Dynamic field - doesn't get constructed during static initialization, can be constructed multiple times
	RF_WillBeLoaded = 0x08000000, // This object was constructed during load and will be loaded shortly
};
)";

		definedStructs.push_back(definedStruct);

		return definedStructs;
	}
}
