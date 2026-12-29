#pragma once

#include "Core/Export/ExportOptions.hpp"
#include "Core/Export/Languages/TypeModel.hpp"

#include <filesystem>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace Languages
{
	enum class ConstantKind
	{
		Boolean,
		Integer,
		Address,
		Text,
	};

	struct Constant
	{
		std::string name;
		ConstantKind kind = ConstantKind::Integer;
		std::string value;
	};

	struct RuntimeDecryption
	{
		DecryptionWriter::Plan plan;
		std::string_view helpers;
		std::string source;
		int nameSize = 8;

		[[nodiscard]] bool DecryptsNamesLate() const { return nameSize < 8 && !plan.nameFields.empty(); }
	};

	struct Writer
	{
		NameRules rules;
		std::string_view templateFolder;
		std::string_view packageFolder;
		std::string_view fileExtension;
		std::string_view layoutFile;
		std::string_view testComment;
		std::string_view decryptionFile;
		void (*writePackage)(std::ostream& stream, const TypeModel& model, const Package& package, const ExportOptions& options) = nullptr;
		void (*writeIndex)(const std::filesystem::path& directory, const TypeModel& model) = nullptr;
		void (*writeLayout)(std::ostream& stream, const std::vector<Constant>& constants) = nullptr;
		void (*writeDecryption)(std::ostream& stream, const RuntimeDecryption& decryption) = nullptr;
	};

	[[nodiscard]] const Writer& RustWriter();

	[[nodiscard]] const Writer& CSharpWriter();

	[[nodiscard]] const Writer& LuaWriter();
}
