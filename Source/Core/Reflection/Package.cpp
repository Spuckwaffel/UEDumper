#include "Core/Reflection/Package.hpp"

#include <algorithm>
#include <cctype>

namespace Reflection
{
	namespace
	{
		constexpr std::string_view basicTypePackageName = "BasicType";

		char LowerCase(const char character)
		{
			return static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
		}
	}

	bool Package::Compare(const Package& first, const Package& second)
	{
		const bool firstIsBasicType = first.packageName == basicTypePackageName;
		const bool secondIsBasicType = second.packageName == basicTypePackageName;

		if (firstIsBasicType || secondIsBasicType)
			return firstIsBasicType && !secondIsBasicType;

		return std::ranges::lexicographical_compare(first.packageName, second.packageName, {}, LowerCase, LowerCase);
	}
}
