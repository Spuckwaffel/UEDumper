#pragma once

#include "Core/Reflection/FieldType.hpp"

#include <string>

namespace Reflection
{
	struct Member
	{
		FieldType type;
		std::string name;
		int offset = 0;
		int size = 0;
		int arrayDim = 0;
		bool missed = false;
		bool isBit = false;
		int bitOffset = 0;
		bool userEdited = false;
		int declarationIndex = -1;

		explicit operator bool() const { return size > 0; }

		bool operator==(const Member& other) const { return other.name == name && other.offset == offset && other.bitOffset == bitOffset; }
	};
}
