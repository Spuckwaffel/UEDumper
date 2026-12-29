#pragma once

#include "Core/Dump/DumpProgress.hpp"
#include "Core/Reflection/Database.hpp"

#include <string>
#include <vector>

namespace PackageSorter
{
	struct MergedPackage
	{
		std::vector<const Reflection::Package*> mergedPackages;
		Reflection::Package package;
	};

	[[nodiscard]] std::string MergedPackageComment(const MergedPackage& merged);

	[[nodiscard]] std::vector<MergedPackage*> Sort(const Reflection::Database& database, std::vector<MergedPackage>& mergedPackages, DumpProgress& progress);
}
