#pragma once

#include <cstdint>
#include <string_view>

namespace Reflection::BasicTypes
{
	inline constexpr std::string_view Boolean = "bool";
	inline constexpr std::string_view UnsignedChar = "unsigned char";
	inline constexpr std::string_view Char = "char";
	inline constexpr std::string_view UInt8 = "uint8_t";
	inline constexpr std::string_view UInt16 = "uint16_t";
	inline constexpr std::string_view UInt32 = "uint32_t";
	inline constexpr std::string_view UInt64 = "uint64_t";
	inline constexpr std::string_view Int8 = "int8_t";
	inline constexpr std::string_view Int16 = "int16_t";
	inline constexpr std::string_view Int32 = "int32_t";
	inline constexpr std::string_view Int64 = "int64_t";
	inline constexpr std::string_view Float = "float";
	inline constexpr std::string_view Double = "double";

	constexpr int Size(const std::string_view typeName)
	{
		if (typeName == Boolean)
			return sizeof(bool);

		if (typeName == Char || typeName == UnsignedChar)
			return sizeof(char);

		if (typeName == UInt8 || typeName == Int8)
			return sizeof(int8_t);

		if (typeName == UInt16 || typeName == Int16)
			return sizeof(int16_t);

		if (typeName == UInt32 || typeName == Int32)
			return sizeof(int32_t);

		if (typeName == UInt64 || typeName == Int64)
			return sizeof(int64_t);

		if (typeName == Float)
			return sizeof(float);

		if (typeName == Double)
			return sizeof(double);

		return -1;
	}
}
