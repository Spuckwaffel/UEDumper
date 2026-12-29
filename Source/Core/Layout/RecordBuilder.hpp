#pragma once

#include <algorithm>

enum class CompilerAbi
{
	Msvc,
	Itanium,
};

struct RecordSize
{
	int size = 0;
	int dataSize = 0;
	int alignment = 1;
};

class RecordBuilder
{
public:
	static constexpr int pointerSize = 8;
	static constexpr int arraySize = 16;

	constexpr RecordBuilder() = default;

	constexpr RecordBuilder(const RecordSize& base, const CompilerAbi abi) : cursor(abi == CompilerAbi::Itanium ? base.dataSize : base.size), alignment(base.alignment) {}

	constexpr int Add(const int fieldSize, const int fieldAlignment)
	{
		cursor = (cursor + fieldAlignment - 1) / fieldAlignment * fieldAlignment;

		const int offset = cursor;
		cursor += fieldSize;
		alignment = std::max(alignment, fieldAlignment);

		return offset;
	}

	constexpr int AddPointer() { return Add(pointerSize, pointerSize); }

	[[nodiscard]] constexpr RecordSize Finish() const { return { (cursor + alignment - 1) / alignment * alignment, cursor, alignment }; }

private:
	int cursor = 0;
	int alignment = 1;
};
