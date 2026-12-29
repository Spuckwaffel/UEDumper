#include "Core/Live/Values.hpp"

#include "Core/Engine/Engine.hpp"

#include <algorithm>

namespace
{
	int StructSize(const Reflection::Struct* structure)
	{
		if (!structure)
			return 0;

		return structure->maxSize > 0 ? structure->maxSize : structure->size;
	}

	bool HasEnumValue(const Reflection::Enum& enumInfo, const int64_t value)
	{
		return std::ranges::any_of(enumInfo.members, [value](const std::pair<std::string, int64_t>& entry) { return entry.second == value; });
	}

	int64_t DecodeEnumValue(const Reflection::Enum* enumInfo, const uint64_t rawValue, const int size)
	{
		const auto bitCount = size * 8;
		const auto unsignedValue = static_cast<int64_t>(rawValue);

		if (!enumInfo || bitCount >= 64 || !(rawValue & (uint64_t{ 1 } << (bitCount - 1))))
			return unsignedValue;

		const auto signedValue = static_cast<int64_t>(rawValue | ~((uint64_t{ 1 } << bitCount) - 1));

		if (HasEnumValue(*enumInfo, signedValue) && !HasEnumValue(*enumInfo, unsignedValue))
			return signedValue;

		return unsignedValue;
	}
}

Live::FieldValue::FieldValue(const ValueReader* reader, SnapshotStorage storage, Reflection::Member info, const size_t storageOffset, const uint64_t address, const StructLayoutMode layoutMode)
	: reader(reader), storage(std::move(storage)), info(std::move(info)), storageOffset(storageOffset), address(address), layoutMode(layoutMode)
{
}

bool Live::FieldValue::IsValid() const
{
	if (!reader || !storage || info.size <= 0)
		return false;

	const auto fieldSize = static_cast<size_t>(GetSize());

	return storageOffset <= storage->size() && fieldSize <= storage->size() - storageOffset;
}

int Live::FieldValue::GetSize() const
{
	return reader ? reader->GetLayout().MemberStorageSize(info) : 0;
}

std::span<const std::byte> Live::FieldValue::GetBytes() const
{
	if (!IsValid())
		return {};

	return { storage->data() + storageOffset, static_cast<size_t>(GetSize()) };
}

bool Live::FieldValue::IsStruct() const
{
	return reader && !info.missed && info.type.kind == PropertyKind::StructProperty && reader->GetLayout().FindStruct(info.type.name) != nullptr;
}

bool Live::FieldValue::IsEnum() const
{
	return reader && !info.missed && !info.isBit && reader->GetLayout().FindEnum(EnumNameOf(info.type)) != nullptr;
}

Live::StructValue Live::FieldValue::AsStruct() const
{
	if (!IsValid() || !IsStruct())
		return {};

	const auto structInfo = reader->GetLayout().FindStruct(info.type.name);
	if (StructSize(structInfo) <= 0 || StructSize(structInfo) > GetSize())
		return {};

	return { reader, storage, structInfo, storageOffset, address, layoutMode };
}

Live::EnumValue Live::FieldValue::AsEnum() const
{
	if (!IsValid() || !IsEnum())
		return {};

	const auto elementSize = reader->GetLayout().MemberElementSize(info);
	if (elementSize <= 0 || elementSize > static_cast<int>(sizeof(uint64_t)) || elementSize > GetSize())
		return {};

	uint64_t rawValue = 0;
	std::memcpy(&rawValue, storage->data() + storageOffset, static_cast<size_t>(elementSize));

	return { *reader, EnumNameOf(info.type), rawValue, elementSize };
}

std::string Live::FieldValue::AsString() const
{
	if (!IsValid())
		return {};

	if (info.type.kind == PropertyKind::NameProperty)
		return reader->DecodeFName(GetBytes(), address);

	if (info.type.name == "FText")
		return reader->ReadFText(address);

	if (info.type.name != "FString")
		return {};

	const auto header = ParseArrayHeader(GetBytes());
	if (!header)
		return {};

	return reader->ReadUtf16(header->data, std::min(header->count, maxStringLength));
}

Live::WeakObjectReference Live::FieldValue::AsWeakObject() const
{
	return As<WeakObjectReference>();
}

Live::StructValue::StructValue(const ValueReader* reader, SnapshotStorage storage, const Reflection::Struct* info, const size_t storageOffset, const uint64_t address, const StructLayoutMode layoutMode)
	: reader(reader), storage(std::move(storage)), info(info), storageOffset(storageOffset), address(address), layoutMode(layoutMode)
{
}

bool Live::StructValue::IsValid() const
{
	const auto size = static_cast<size_t>(StructSize(info));

	return reader && storage && size > 0 && storageOffset <= storage->size() && size <= storage->size() - storageOffset;
}

int Live::StructValue::GetSize() const
{
	return IsValid() ? StructSize(info) : 0;
}

std::vector<Reflection::Member> Live::StructValue::GetFields() const
{
	if (!IsValid())
		return {};

	return reader->GetLayout().BuildStructLayout(info, layoutMode);
}

size_t Live::StructValue::GetFieldCount() const
{
	return GetFields().size();
}

Live::FieldValue Live::StructValue::MakeField(Reflection::Member member) const
{
	const auto size = GetSize();
	if (member.offset < 0 || member.offset >= size)
		return {};

	auto fieldEnd = size;

	for (const auto& candidate : reader->GetLayout().BuildStructLayout(info, StructLayoutMode::ReflectedFields))
	{
		if (candidate.offset > member.offset)
			fieldEnd = std::min(fieldEnd, candidate.offset);
	}

	const auto availableSize = fieldEnd - member.offset;
	const auto reflectedSize = reader->GetLayout().MemberStorageSize(member);

	if (availableSize <= 0 || reflectedSize <= 0)
		return {};

	if (reflectedSize > availableSize)
	{
		member.size = availableSize;
		member.arrayDim = 1;
	}

	const auto fieldOffset = static_cast<size_t>(member.offset);

	return { reader, storage, std::move(member), storageOffset + fieldOffset, address + fieldOffset, layoutMode };
}

Live::FieldValue Live::StructValue::GetAt(const size_t index) const
{
	if (!IsValid())
		return {};

	auto fields = GetFields();
	if (index >= fields.size())
		return {};

	return MakeField(std::move(fields[index]));
}

Live::EnumValue::EnumValue(const ValueReader& reader, std::string enumName, const uint64_t rawValue, const int size) : reader(&reader), enumName(std::move(enumName)), size(size)
{
	value = DecodeEnumValue(reader.GetLayout().FindEnum(this->enumName), rawValue, size);
}

const Reflection::Enum* Live::EnumValue::GetInfo() const
{
	return IsValid() && reader ? reader->GetLayout().FindEnum(enumName) : nullptr;
}

std::string Live::EnumValue::GetName() const
{
	const auto enumInfo = GetInfo();
	if (!enumInfo)
		return {};

	const auto entry = std::ranges::find_if(enumInfo->members, [this](const std::pair<std::string, int64_t>& member) { return member.second == value; });

	return entry != enumInfo->members.end() ? entry->first : std::string();
}

std::string Live::EnumValue::ToString() const
{
	if (!IsValid())
		return {};

	if (auto name = GetName(); !name.empty())
		return name;

	return enumName + "(" + std::to_string(value) + ")";
}

std::string Live::EnumNameOf(const Reflection::FieldType& type)
{
	if (type.kind == PropertyKind::EnumProperty)
		return type.name;

	if (type.kind == PropertyKind::ByteProperty && type.subTypes.size() == 1)
		return type.subTypes[0].name;

	return {};
}

Live::ValueReader::ValueReader(Engine& engine, const Reflection::Database& database) : engine(engine), layout(database, engine.Offsets().name.record.size) {}

const Process& Live::ValueReader::GetProcess() const
{
	return engine.GetProcess();
}

Live::StructValue Live::ValueReader::ReadStruct(const uint64_t structAddress, const Reflection::Struct* structure, const StructLayoutMode layoutMode) const
{
	const auto size = StructSize(structure);
	if (!structAddress || size <= 0)
		return {};

	auto bytes = std::make_shared<std::vector<std::byte>>(static_cast<size_t>(size));
	GetProcess().Read(structAddress, bytes->data(), bytes->size());

	return { this, std::move(bytes), structure, 0, structAddress, layoutMode };
}

Live::TextLayout Live::ValueReader::GetTextLayout() const
{
	TextLayout textLayout;

	if (const auto dataMember = Layout::FindMember(layout.FindStruct("FText"), "Data"))
		textLayout.dataOffset = dataMember->offset;

	const auto textData = layout.FindStruct("FTextData");

	if (const auto textMember = Layout::FindMember(textData, "Name"))
		textLayout.textOffset = textMember->offset;

	if (const auto lengthMember = Layout::FindMember(textData, "Length"))
		textLayout.lengthOffset = lengthMember->offset;

	return textLayout;
}

std::string Live::ValueReader::ReadFText(const uint64_t address, const int maxLength) const
{
	if (!address)
		return {};

	const auto textLayout = GetTextLayout();
	const auto& process = GetProcess();

	const auto textData = process.Read<uint64_t>(address + static_cast<uint64_t>(textLayout.dataOffset));
	if (!textData)
		return {};

	const auto text = process.Read<uint64_t>(textData + static_cast<uint64_t>(textLayout.textOffset));
	const auto length = process.Read<int32_t>(textData + static_cast<uint64_t>(textLayout.lengthOffset));

	return ReadUtf16(text, std::clamp(length, 0, maxLength));
}

std::string Live::ValueReader::DecodeFName(const std::span<const std::byte> nameBytes, const uint64_t address) const
{
	if (nameBytes.size() < static_cast<size_t>(layout.NameSize()))
		return {};

	return engine.Names().ToString(engine.DecodeName(reinterpret_cast<const uint8_t*>(nameBytes.data()), address));
}

std::string Live::ValueReader::ReadUtf16(const uint64_t address, const int length) const
{
	if (!address || length <= 0)
		return {};

	std::vector<std::byte> text(static_cast<size_t>(length) * sizeof(char16_t));
	GetProcess().Read(address, text.data(), text.size());

	return DecodeUtf16(text);
}
