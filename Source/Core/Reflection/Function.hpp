#pragma once

#include "Core/Reflection/FieldType.hpp"

#include <cstdint>
#include <format>
#include <string>
#include <vector>

namespace Reflection
{
	struct Struct;

	struct FunctionParameter
	{
		FieldType type;
		std::string name;
		uint64_t propertyFlags = 0;
		int arrayDim = 0;
		int offset = 0;
		int size = 0;
	};

	struct Function
	{
		Struct* owningStruct = nullptr;
		uint64_t memoryAddress = 0;
		FieldType returnType;
		std::vector<FunctionParameter> parameters;
		std::string fullName;
		std::string cppName;
		std::string functionFlags;
		uint32_t flags = 0;
		int parmsSize = 0;
		int returnOffset = -1;
		int returnSize = 0;
		uint64_t binaryOffset = 0;
		std::string customExecClass;
		uint64_t customExecOffset = 0;

		[[nodiscard]] uint64_t CodeOffset() const { return binaryOffset != 0 ? binaryOffset : customExecOffset; }

		[[nodiscard]] std::string CustomExecName(const int functionsAtOffset) const { return functionsAtOffset > 1 ? std::format("{}_shared{}", cppName, functionsAtOffset) : cppName; }

		[[nodiscard]] std::string OffsetText() const
		{
			auto text = std::format("[0x{:x}]", binaryOffset);

			if (customExecOffset != 0)
				text += std::format(" [{} 0x{:x}]", customExecClass, customExecOffset);

			return text;
		}
	};
}
