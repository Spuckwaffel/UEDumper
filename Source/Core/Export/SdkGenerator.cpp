#include "Core/Export/SdkGenerator.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Base/TextHelpers.hpp"
#include "Core/Engine/Engine.hpp"
#include "Core/Export/BasicType.hpp"
#include "Core/Export/ExportHelpers.hpp"
#include "Core/Export/FeatureFlags.hpp"
#include "Core/Export/Identifier.hpp"
#include "Core/Export/PackageSorter.hpp"
#include "Core/Export/SdkTemplate.hpp"
#include "Core/Layout/MemberOffsets.hpp"
#include "Core/Reflection/Enum.hpp"
#include "Core/Reflection/FieldType.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <fstream>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace SdkGenerator
{
	namespace
	{
		constexpr uint64_t OutParmFlag = 0x0000000000000100;
		constexpr uint64_t ConstParmFlag = 0x0000000000000002;
		constexpr uint64_t ReferenceParmFlag = 0x0000000008000000;
		constexpr uint32_t StaticFunctionFlag = 0x00002000;

		constexpr const char* ObjectClassPath = "/Script/CoreUObject.Object";

		constexpr const char* InProcessMemoryAccess = R"(	namespace Memory
	{
		template <typename T>
		T Read(const uint64_t address)
		{
			T value{};
			std::memcpy(&value, reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), sizeof(T));

			return value;
		}

		uint64_t BaseAddress();

		uint64_t ModuleBaseAddress(const char* moduleName);
	}
)";

		constexpr const char* ObjectRuntimeDeclarations = R"(
	static int32_t ObjectCount();
	static class UObject* ObjectAt(int32_t index);
	static class UObject* FindObjectByPath(const std::string& pathName);

	template <typename T = UObject>
	static T* FindObject(const std::string& pathName)
	{
		return static_cast<T*>(FindObjectByPath(pathName));
	}

	std::string GetName() const;
	std::string GetPathName() const;
	class UClass* GetClass() const;
	class UObject* GetOuter() const;
	bool IsA(const class UClass* baseClass) const;
	void ProcessEvent(class UFunction* function, void* parameters) const;
)";

		struct ParameterPlan
		{
			std::string name;
			std::string storageType;
			std::string declarationType;
			int offset = 0;
			int size = 0;
			int arrayDim = 1;
			bool copyIn = true;
			bool copyOut = false;
		};

		struct FunctionPlan
		{
			const Reflection::Function* function = nullptr;
			std::string name;
			std::string parametersStruct;
			std::string returnType;
			std::string returnMemberName;
			bool isStatic = false;
			bool callable = false;
			std::vector<ParameterPlan> parameters;
		};

		struct ClassPlan
		{
			bool hasStaticClass = false;
			std::vector<FunctionPlan> functions;
		};

		std::string EscapeString(const std::string& text)
		{
			std::string escaped;
			escaped.reserve(text.size());

			for (const char character : text)
			{
				if (character == '\\' || character == '"')
					escaped += '\\';

				escaped += character;
			}

			return escaped;
		}

		std::string QualifyTypeNames(const std::string& type, const std::unordered_set<std::string>& memberNames)
		{
			if (memberNames.empty())
				return type;

			std::string qualified;
			size_t index = 0;

			while (index < type.size())
			{
				if (!TextHelpers::IsIdentifierCharacter(type[index]))
				{
					qualified += type[index++];
					continue;
				}

				size_t end = index;

				while (end < type.size() && TextHelpers::IsIdentifierCharacter(type[end]))
					end++;

				const auto word = type.substr(index, end - index);

				const bool isName = !std::isdigit(static_cast<unsigned char>(word.front()));
				const bool isQualified = index > 0 && type[index - 1] == ':';

				if (isName && !isQualified && memberNames.contains(word))
					qualified += "::";

				qualified += word;
				index = end;
			}

			return qualified;
		}

		std::string DefaultObjectPath(const std::string& classPath)
		{
			const auto nameStart = classPath.find_last_of('.');
			if (nameStart == std::string::npos)
				return "Default__" + classPath;

			return classPath.substr(0, nameStart + 1) + "Default__" + classPath.substr(nameStart + 1);
		}

		constexpr const char* MasterHeaderPreamble = R"(
/********************************************************
*                                                       *
*     SDK generated using UEDumper by Spuckwaffel.		*
*                                                       *
********************************************************/

/// Include this file into your project.
/// If there are still structs missing, read the Engine/Generation/BasicType file.
/// All manual defined structs are in BasicType.h

#include <cstddef>
#include <cstdint>
#include <string>

#define SDK_UNDEFINED(__ssize__, __cnt__, ...) char undefined##__cnt__[__ssize__]; //
#define __um(...) // x

)";

		bool DerivesFrom(const Reflection::Struct* structure, const Reflection::Struct* base)
		{
			for (; structure; structure = structure->supers.empty() ? nullptr : structure->supers.front())
			{
				if (structure == base)
					return true;
			}

			return false;
		}

		bool EmptyBaseCollides(const Reflection::Struct& structure)
		{
			if (!structure.inherited || structure.supers.empty() || structure.InheritedSize() > 0)
				return false;

			const auto* base = structure.supers.front();

			return std::ranges::any_of(structure.definedMembers, [base](const Reflection::Member& member) { return member.offset == 0 && member.type.info && DerivesFrom(member.type.info->structure, base); });
		}

		class PackageWriter
		{
		public:
			PackageWriter(const Reflection::Database& database, const int featureFlags, const ExportOptions& options, const std::unordered_map<std::string, std::string>& originalPackageToMerged)
				: featureFlags(featureFlags), options(options), originalPackageToMerged(originalPackageToMerged), unknownTypes(database.UnknownTypes().begin(), database.UnknownTypes().end())
			{
			}

			void Write(std::ostream& stream, const Reflection::Package& package)
			{
				for (const auto* structure : package.combinedStructsAndClasses)
				{
					if (IsInternal() && structure->isClass)
						classPlans.emplace(structure, PlanClass(*structure));
				}

				stream << "#pragma once\n";

				if (featureFlags & FeatureFlags::Sdk::AddIncludes)
				{
					for (const auto* dependency : package.dependencyPackages)
					{
						const auto mergedIt = originalPackageToMerged.find(dependency->packageName);
						const auto& packageName = mergedIt != originalPackageToMerged.end() ? mergedIt->second : dependency->packageName;

						stream << "#include \"" << packageName << ".h\"" << std::endl;
					}
				}
				else
				{
					for (const auto* dependency : package.dependencyPackages)
						stream << "/// dependency: " << dependency->packageName << std::endl;
				}

				stream << "\n";
				stream << "#pragma pack(push, 0x1)\n" << std::endl;

				if (featureFlags & FeatureFlags::Sdk::ForwardDeclarations)
				{
					WriteForwardDeclarations(stream, package.combinedStructsAndClasses);
					stream << "\n";
				}

				if (IsInternal())
					WriteSignatureDeclarations(stream, package);

				WriteEnums(stream, package.enums);

				if (featureFlags & FeatureFlags::Sdk::StructsBeforeClasses)
				{
					std::vector<Reflection::Struct*> structs;
					std::vector<Reflection::Struct*> classes;

					for (auto* structure : package.combinedStructsAndClasses)
					{
						if (structure->isClass)
							classes.push_back(structure);
						else
							structs.push_back(structure);
					}

					WriteStructs(stream, structs);
					WriteStructs(stream, classes);
				}
				else
					WriteStructs(stream, package.combinedStructsAndClasses);

				stream << "#pragma pack(pop)\n\n" << std::endl;

				if (options.sizeAsserts)
					WriteObjectSizeAsserts(stream, package.combinedStructsAndClasses);

				if (options.offsetAsserts)
					WriteMemberAsserts(stream, package.combinedStructsAndClasses);
			}

		private:
			static bool AnySubTypeUndefined(const Reflection::FieldType& type, const std::unordered_set<std::string>* unknownNames)
			{
				if (type.IsDelegate())
					return false;

				for (const auto& subType : type.subTypes)
				{
					if (unknownNames && unknownNames->contains(subType.name))
						return true;
					if (subType.clickable && !subType.info)
						return true;
					if (subType.kind == PropertyKind::Unknown)
						return true;
					if (!subType.subTypes.empty() && AnySubTypeUndefined(subType, unknownNames))
						return true;
				}

				return false;
			}

			static bool IsMemberUndefined(const Reflection::Member& member)
			{
				if (!member.type.info)
					return true;

				return AnySubTypeUndefined(member.type, nullptr);
			}

			bool AreParametersUndefined(const Reflection::Function& function) const
			{
				if (function.returnType.kind == PropertyKind::Unknown || unknownTypes.contains(function.returnType.name))
					return true;

				for (const auto& parameter : function.parameters)
				{
					if (parameter.type.kind == PropertyKind::Unknown || unknownTypes.contains(parameter.type.name))
						return true;
					if (AnySubTypeUndefined(parameter.type, &unknownTypes))
						return true;
				}

				return AnySubTypeUndefined(function.returnType, &unknownTypes);
			}

			static void WriteForwardDeclarations(std::ostream& stream, const std::vector<Reflection::Struct*>& structures)
			{
				std::set<std::string> declarations;

				for (const auto* structure : structures)
				{
					if (structure->isClass)
						declarations.insert("class " + Identifier::Sanitize(structure->cppName));
				}

				for (const auto& declaration : declarations)
					stream << declaration << ";" << std::endl;
			}

			void WriteEnums(std::ostream& stream, const std::vector<Reflection::Enum>& enums) const
			{
				std::unordered_set<std::string> definedEnums;

				for (const auto& enumeration : enums)
				{
					if (!definedEnums.insert(enumeration.cppName).second)
						continue;

					if (options.typeComments)
					{
						stream << "/// Enum " << enumeration.fullName << std::endl;
						stream << "/// " << std::format("Size: 0x{:02} ({} bytes)", enumeration.size, enumeration.size) << std::endl;
					}

					stream << "enum class " << Identifier::Sanitize(enumeration.cppName) << " : " << enumeration.type << std::endl;
					stream << "{" << std::endl;

					size_t memberNumber = 0;
					std::vector<std::string> usedNames;

					for (const auto& [memberName, memberValue] : enumeration.members)
					{
						memberNumber++;

						std::string name = Identifier::Sanitize(memberName);

						if (name.empty())
							name = "noname";

						if (std::ranges::find(usedNames, name) != usedNames.end())
							name += std::to_string(memberNumber);

						usedNames.push_back(name);

						stream << std::format("\t{:<80} = {}{}", name, Identifier::EnumValue(enumeration.type, memberValue), memberNumber == enumeration.members.size() ? "" : ",") << std::endl;
					}

					stream << "};\n\n";
				}
			}

			[[nodiscard]] bool IsInternal() const { return featureFlags & FeatureFlags::Sdk::FunctionBodies; }

			static std::vector<std::string> EmittedMemberNames(const Reflection::Struct& structure)
			{
				std::vector<std::string> usedNames;
				int duplicateCounter = 0;

				for (size_t memberIndex = 0; memberIndex < structure.cookedMembers.size(); memberIndex++)
				{
					std::string name = Identifier::Sanitize(structure.CookedMember(memberIndex).name, true);

					if (name.empty())
						name = "noname";

					if (std::ranges::find(usedNames, name) != usedNames.end())
						name += std::to_string(duplicateCounter++);

					usedNames.push_back(name);
				}

				return usedNames;
			}

			static std::unordered_set<std::string> MemberNamesInScope(const Reflection::Struct& structure)
			{
				std::unordered_set<std::string> names;

				for (const auto* super : structure.supers)
				{
					const auto superNames = EmittedMemberNames(*super);
					names.insert(superNames.begin(), superNames.end());
				}

				const auto ownNames = EmittedMemberNames(structure);
				names.insert(ownNames.begin(), ownNames.end());

				return names;
			}

			static std::string UniqueName(const std::string& baseName, std::unordered_set<std::string>& usedNames)
			{
				std::string name = baseName.empty() ? "Parameter" : baseName;

				for (int duplicateCounter = 1; usedNames.contains(name); duplicateCounter++)
					name = baseName + std::to_string(duplicateCounter);

				usedNames.insert(name);
				return name;
			}

			static bool HasValidParameterLayout(const FunctionPlan& plan)
			{
				const auto& function = *plan.function;

				std::vector<std::pair<int, int>> fields;

				for (const auto& parameter : plan.parameters)
					fields.emplace_back(parameter.offset, parameter.size);

				if (function.returnOffset >= 0)
					fields.emplace_back(function.returnOffset, function.returnSize);

				if (fields.empty())
					return true;

				std::ranges::sort(fields);

				int cursor = 0;

				for (const auto& [offset, size] : fields)
				{
					if (size <= 0 || offset < cursor)
						return false;

					cursor = offset + size;
				}

				return cursor <= function.parmsSize;
			}

			FunctionPlan PlanFunction(const Reflection::Struct& structure, const Reflection::Function& function, const std::unordered_set<std::string>& memberNames, std::unordered_set<std::string>& usedFunctionNames) const
			{
				FunctionPlan plan;
				plan.function = &function;
				plan.name = UniqueName(Identifier::Sanitize(function.cppName), usedFunctionNames);
				plan.parametersStruct = Identifier::Sanitize(structure.cppName) + "_" + plan.name;
				plan.isStatic = (function.flags & StaticFunctionFlag) != 0;
				plan.returnType = QualifyTypeNames(function.returnType.ToCpp(), memberNames);

				std::unordered_set<std::string> usedParameterNames{ "functionObject", "functionParameters", "defaultObject" };

				for (const auto& parameter : function.parameters)
				{
					ParameterPlan parameterPlan;
					parameterPlan.name = UniqueName(Identifier::Sanitize(parameter.name), usedParameterNames);
					parameterPlan.storageType = QualifyTypeNames(parameter.type.ToCpp(), memberNames);
					parameterPlan.offset = parameter.offset;
					parameterPlan.size = parameter.size;
					parameterPlan.arrayDim = std::max(parameter.arrayDim, 1);

					const bool isOut = (parameter.propertyFlags & OutParmFlag) != 0;
					const bool isConst = (parameter.propertyFlags & ConstParmFlag) != 0;
					const bool isReference = (parameter.propertyFlags & ReferenceParmFlag) != 0;

					if (parameterPlan.arrayDim > 1)
						parameterPlan.declarationType = parameterPlan.storageType + "*";
					else if (isOut && !isConst)
						parameterPlan.declarationType = parameterPlan.storageType + "&";
					else if (isReference && isConst)
						parameterPlan.declarationType = parameterPlan.storageType.ends_with('*') ? parameterPlan.storageType + " const&" : "const " + parameterPlan.storageType + "&";
					else
						parameterPlan.declarationType = parameterPlan.storageType;

					parameterPlan.copyOut = isOut && !isConst;
					parameterPlan.copyIn = !isOut || isReference || isConst;

					plan.parameters.push_back(std::move(parameterPlan));
				}

				if (function.returnOffset >= 0)
					plan.returnMemberName = UniqueName("ReturnValue", usedParameterNames);

				const bool hasParameterLayout = function.parmsSize > 0 || (function.parameters.empty() && function.returnOffset < 0);

				plan.callable = !AreParametersUndefined(function) && hasParameterLayout && HasValidParameterLayout(plan);

				return plan;
			}

			ClassPlan PlanClass(const Reflection::Struct& structure)
			{
				ClassPlan classPlan;

				const auto memberNames = EmittedMemberNames(structure);
				std::unordered_set<std::string> usedFunctionNames(memberNames.begin(), memberNames.end());
				usedFunctionNames.insert(Identifier::Sanitize(structure.cppName));

				if (EngineName::Equals(structure.fullName, ObjectClassPath))
				{
					for (const auto* runtimeName : { "ObjectCount", "ObjectAt", "FindObjectByPath", "FindObject", "GetName", "GetPathName", "IsA", "ProcessEvent" })
						usedFunctionNames.insert(runtimeName);
				}

				classPlan.hasStaticClass = !usedFunctionNames.contains("StaticClass");
				usedFunctionNames.insert("StaticClass");

				std::unordered_set<std::string> generatedFunctions;
				const auto memberNamesInScope = MemberNamesInScope(structure);

				for (const auto& function : structure.functions)
				{
					if (!generatedFunctions.insert(function.fullName).second)
					{
						Logger::Log(LogLevel::Warning, "SDK GEN", "WARNING: Duplicate function %s in struct %s. Skipping...", function.fullName.c_str(), structure.fullName.c_str());
						continue;
					}

					classPlan.functions.push_back(PlanFunction(structure, function, memberNamesInScope, usedFunctionNames));
				}

				return classPlan;
			}

			static std::string Declaration(const FunctionPlan& plan)
			{
				std::string declaration = plan.returnType + " " + plan.name + "(";

				for (size_t index = 0; index < plan.parameters.size(); index++)
				{
					if (index > 0)
						declaration += ", ";

					declaration += plan.parameters[index].declarationType + " " + plan.parameters[index].name;
				}

				return declaration + ")";
			}

			static void CollectDeclaredTypes(const Reflection::FieldType& type, std::set<std::string>& declarations)
			{
				if (type.kind == PropertyKind::StructProperty && type.info && type.info->kind == Reflection::TypeKind::Struct)
					declarations.insert("struct " + Reflection::MakeValidIdentifier(type.name) + ";");
				else if (type.info && type.info->kind == Reflection::TypeKind::Enum && type.info->enumeration)
					declarations.insert("enum class " + Reflection::MakeValidIdentifier(type.name) + " : " + type.info->enumeration->type + ";");

				for (const auto& subType : type.subTypes)
					CollectDeclaredTypes(subType, declarations);
			}

			void WriteSignatureDeclarations(std::ostream& stream, const Reflection::Package& package) const
			{
				std::set<std::string> declarations;

				for (const auto* structure : package.combinedStructsAndClasses)
				{
					const auto classPlan = classPlans.find(structure);
					if (classPlan == classPlans.end())
						continue;

					for (const auto& plan : classPlan->second.functions)
					{
						if (!plan.callable)
							continue;

						CollectDeclaredTypes(plan.function->returnType, declarations);

						for (const auto& parameter : plan.function->parameters)
							CollectDeclaredTypes(parameter.type, declarations);
					}
				}

				for (const auto& declaration : declarations)
					stream << declaration << std::endl;

				if (!declarations.empty())
					stream << "\n";
			}

			void WriteFunctionDeclarations(std::ostream& stream, const Reflection::Struct& structure) const
			{
				const auto classPlan = classPlans.find(&structure);
				if (classPlan == classPlans.end())
					return;

				if (EngineName::Equals(structure.fullName, ObjectClassPath))
					stream << ObjectRuntimeDeclarations;

				if (classPlan->second.hasStaticClass)
					stream << "\n\tstatic class UClass* StaticClass();" << std::endl;

				if (!classPlan->second.functions.empty())
					stream << "\n\t/// Functions" << std::endl;

				for (const auto& plan : classPlan->second.functions)
				{
					const auto& function = *plan.function;

					stream << "\t// Function " << function.fullName << std::endl;

					const std::string declaration = (plan.isStatic ? "static " : "") + Declaration(plan) + ";";

					if (plan.callable)
						stream << std::format("\t{:<120} // {} {:<20} ", declaration, function.OffsetText(), function.functionFlags) << std::endl;
					else
						stream << std::format("\t// {:<117} // {} {:<20} ", declaration, function.OffsetText(), function.functionFlags) << std::endl;
				}
			}

			void WriteFunctions(std::ostream& stream, const Reflection::Struct& structure) const
			{
				if (IsInternal())
				{
					WriteFunctionDeclarations(stream, structure);
					return;
				}

				if (!options.functionComments)
					return;

				if (!structure.functions.empty())
					stream << "\n\n\t/// Functions" << std::endl;

				std::unordered_set<std::string> generatedFunctions;

				for (const auto& function : structure.functions)
				{
					if (!generatedFunctions.insert(function.fullName).second)
					{
						Logger::Log(LogLevel::Warning, "SDK GEN", "WARNING: Duplicate function %s in struct %s. Skipping...", function.fullName.c_str(), structure.fullName.c_str());
						continue;
					}

					stream << "\t// Function " << function.fullName << std::endl;

					std::string signature = function.returnType.ToCpp(true) + " " + Identifier::Sanitize(function.cppName) + "(";
					std::unordered_set<std::string> usedNames;

					for (const auto& parameter : function.parameters)
					{
						std::string parameterType = parameter.type.ToCpp(true);

						if (parameter.arrayDim > 1)
							parameterType += "*";
						else if (parameter.propertyFlags & OutParmFlag)
							parameterType += "&";

						signature += parameterType + " " + UniqueName(Identifier::Sanitize(parameter.name), usedNames) + ", ";
					}

					if (!function.parameters.empty())
						signature.erase(signature.size() - 2);

					signature += ");";
					stream << std::format("\t// {:<120} // {} {:<20} ", signature, function.OffsetText(), function.functionFlags) << std::endl;
				}
			}

		public:
			[[nodiscard]] bool HasCallableCode(const Reflection::Package& package) const
			{
				return std::ranges::any_of(package.combinedStructsAndClasses, [this](const Reflection::Struct* structure) { return classPlans.contains(structure); });
			}

			void WriteParameters(std::ostream& stream, const Reflection::Package& package) const
			{
				stream << "#pragma once\n\n";
				stream << "#pragma pack(push, 0x1)\n\n";
				stream << "namespace Params\n{\n";

				std::vector<std::string> asserts;

				for (const auto* structure : package.combinedStructsAndClasses)
				{
					const auto classPlan = classPlans.find(structure);
					if (classPlan == classPlans.end())
						continue;

					for (const auto& plan : classPlan->second.functions)
					{
						if (plan.callable && (!plan.parameters.empty() || plan.function->returnOffset >= 0))
							WriteParameterStruct(stream, plan, asserts);
					}
				}

				stream << "}\n\n";
				stream << "#pragma pack(pop)\n\n";

				for (const auto& assertion : asserts)
					stream << assertion << std::endl;
			}

			void WriteSource(std::ostream& stream, const Reflection::Package& package, const std::string& packageName) const
			{
				stream << "#include \"../SDK.h\"\n";
				stream << "#include \"" << packageName << "_parameters.h\"\n\n";
				stream << "#include <cstring>\n\n";

				for (const auto* structure : package.combinedStructsAndClasses)
				{
					const auto classPlan = classPlans.find(structure);
					if (classPlan == classPlans.end())
						continue;

					const std::string className = Identifier::Sanitize(structure->cppName);

					if (classPlan->second.hasStaticClass)
					{
						stream << "class UClass* " << className << "::StaticClass()\n{\n";
						stream << "\tstatic auto* classObject = UObject::FindObject<UClass>(\"" << EscapeString(structure->fullName) << "\");\n\n";
						stream << "\treturn classObject;\n}\n\n";
					}

					for (const auto& plan : classPlan->second.functions)
					{
						if (plan.callable)
							WriteFunctionBody(stream, *structure, className, plan);
					}
				}
			}

		private:
			void WriteField(std::ostream& stream, const std::string& declaration, const int offset, const int size) const
			{
				if (options.offsetComments)
					stream << std::format("\t\t{:<110} // 0x{:04X}   (0x{:04X})", declaration, offset, size) << std::endl;
				else
					stream << "\t\t" << declaration << std::endl;
			}

			void WriteParameterStruct(std::ostream& stream, const FunctionPlan& plan, std::vector<std::string>& asserts) const
			{
				struct Field
				{
					int offset = 0;
					int size = 0;
					int arrayDim = 1;
					std::string type;
					std::string name;
				};

				std::vector<Field> fields;

				for (const auto& parameter : plan.parameters)
					fields.push_back({ parameter.offset, parameter.size, parameter.arrayDim, parameter.storageType, parameter.name });

				if (plan.function->returnOffset >= 0)
					fields.push_back({ plan.function->returnOffset, plan.function->returnSize, 1, plan.returnType, plan.returnMemberName });

				std::ranges::sort(fields, {}, &Field::offset);

				stream << "\t// Function " << plan.function->fullName << std::endl;
				stream << "\tstruct " << plan.parametersStruct << " final\n\t{\n";

				int cursor = 0;

				for (const auto& field : fields)
				{
					if (field.offset > cursor)
					{
						const std::string padding = std::format("uint8_t Pad_{:X}[0x{:X}];", cursor, field.offset - cursor);
						WriteField(stream, padding, cursor, field.offset - cursor);
					}

					const std::string name = field.arrayDim > 1 ? std::format("{}[{}]", field.name, field.arrayDim) : field.name;
					const std::string declaration = std::format("{:<50} {};", field.type, name);

					WriteField(stream, declaration, field.offset, field.size);

					if (options.offsetAsserts)
						asserts.push_back(std::format("static_assert(offsetof(Params::{}, {}) == 0x{:04X});", plan.parametersStruct, field.name, field.offset));

					cursor = field.offset + field.size;
				}

				if (plan.function->parmsSize > cursor)
				{
					const std::string padding = std::format("uint8_t Pad_{:X}[0x{:X}];", cursor, plan.function->parmsSize - cursor);
					WriteField(stream, padding, cursor, plan.function->parmsSize - cursor);
				}

				stream << "\t};\n\n";

				if (options.sizeAsserts)
					asserts.push_back(std::format("static_assert(sizeof(Params::{}) == 0x{:04X});", plan.parametersStruct, plan.function->parmsSize));
			}

			static void WriteFunctionBody(std::ostream& stream, const Reflection::Struct& structure, const std::string& className, const FunctionPlan& plan)
			{
				const auto& function = *plan.function;
				const bool hasParameters = !plan.parameters.empty() || function.returnOffset >= 0;
				const bool returnsValue = function.returnOffset >= 0;

				std::string definition = plan.returnType + " " + className + "::" + plan.name + "(";

				for (size_t index = 0; index < plan.parameters.size(); index++)
				{
					if (index > 0)
						definition += ", ";

					definition += plan.parameters[index].declarationType + " " + plan.parameters[index].name;
				}

				stream << "// Function " << function.fullName << std::endl;
				stream << definition << ")\n{\n";
				stream << "\tstatic auto* functionObject = UObject::FindObject<UFunction>(\"" << EscapeString(function.fullName) << "\");\n";

				std::string target = "this";

				if (plan.isStatic)
				{
					target = "defaultObject";

					stream << "\tstatic auto* defaultObject = UObject::FindObject<UObject>(\"" << EscapeString(DefaultObjectPath(structure.fullName)) << "\");\n\n";
					stream << "\tif (!defaultObject)\n\t\treturn" << (returnsValue ? " {}" : "") << ";\n";
				}

				stream << "\n";

				if (hasParameters)
				{
					stream << "\tParams::" << plan.parametersStruct << " functionParameters{};\n";

					for (const auto& parameter : plan.parameters)
					{
						if (!parameter.copyIn)
							continue;

						if (parameter.arrayDim > 1)
							stream << "\tstd::memcpy(functionParameters." << parameter.name << ", " << parameter.name << ", sizeof(functionParameters." << parameter.name << "));\n";
						else
							stream << "\tfunctionParameters." << parameter.name << " = " << parameter.name << ";\n";
					}

					stream << "\n\t" << target << "->ProcessEvent(functionObject, &functionParameters);\n";
				}
				else
				{
					stream << "\t" << target << "->ProcessEvent(functionObject, nullptr);\n";
				}

				bool wroteCopyOut = false;

				for (const auto& parameter : plan.parameters)
				{
					if (!parameter.copyOut)
						continue;

					if (!wroteCopyOut)
						stream << "\n";

					wroteCopyOut = true;

					if (parameter.arrayDim > 1)
						stream << "\tstd::memcpy(" << parameter.name << ", functionParameters." << parameter.name << ", sizeof(functionParameters." << parameter.name << "));\n";
					else
						stream << "\t" << parameter.name << " = functionParameters." << parameter.name << ";\n";
				}

				if (returnsValue)
					stream << "\n\treturn functionParameters." << plan.returnMemberName << ";\n";

				stream << "}\n\n";
			}

		private:
			void WriteStructs(std::ostream& stream, const std::vector<Reflection::Struct*>& structures)
			{
				for (const auto* structure : structures)
				{
					const std::string structName = Identifier::Sanitize(structure->cppName);

					if (std::ranges::find(allNames, structName) != allNames.end())
					{
						classPlans.erase(structure);
						continue;
					}

					allNames.push_back(structName);

					if (options.typeComments)
					{
						stream << (structure->isClass ? "/// Class " : "/// Struct ") << structure->fullName << std::endl;

						const std::string alignment = structure->minAlignment > 0 ? std::to_string(structure->minAlignment) : "n/a";
						stream << "/// "
							   << std::format("Size: 0x{:04X} ({} bytes) (0x{:06X} - 0x{:06X}) align {} MaxSize: 0x{:04X}", structure->size, structure->size, structure->InheritedSize(), structure->size, alignment, structure->maxSize)
							   << std::endl;
					}

					stream << (structure->isClass ? "class " : "struct ") << structName;

					const bool writesBase = structure->inherited && !EmptyBaseCollides(*structure);

					if (writesBase && structure->isClass)
						stream << " : public " << Identifier::Sanitize(structure->supers[0]->cppName);
					else if (writesBase)
						stream << " : " << Identifier::Sanitize(structure->supers[0]->cppName);

					stream << "\n{ " << std::endl;

					if (structure->isClass)
						stream << "public:" << std::endl;

					const auto memberNames = MemberNamesInScope(*structure);

					std::vector<std::string> usedNames;
					int duplicateCounter = 0;

					for (size_t memberIndex = 0; memberIndex < structure->cookedMembers.size(); memberIndex++)
					{
						const auto& member = structure->CookedMember(memberIndex);

						std::string name = Identifier::Sanitize(member.name, true);

						if (name.empty())
							name = "noname";

						if (std::ranges::find(usedNames, name) != usedNames.end())
							name += std::to_string(duplicateCounter++);

						usedNames.push_back(name);

						std::string memberType = QualifyTypeNames(member.type.ToCpp(), memberNames);

						if (member.type.clickable && IsMemberUndefined(member))
						{
							memberType = "SDK_UNDEFINED(" + std::to_string(member.size) + "," + std::to_string(undefinedCount++) + ") /* " + memberType + " */";
							name = "__um(" + member.name + ")";
						}
						else if (member.arrayDim > 1)
							name += "[" + std::to_string(member.arrayDim) + "]";

						if (member.isBit)
							name += " : 1";

						const std::string declaration = std::format("{:<50} {};", memberType, name);

						if (!options.offsetComments)
						{
							stream << "\t" << declaration << std::endl;
							continue;
						}

						if (member.isBit)
							stream << std::format("\t{:<110} // 0x{:04X}:{} (0x{:04X}) ", declaration, member.offset, member.bitOffset, member.size);
						else
							stream << std::format("\t{:<110} // 0x{:04X}   (0x{:04X}) ", declaration, member.offset, member.size);

						stream << " ";

						if (member.userEdited)
							stream << "USER-MODIFIED";
						else if (member.missed)
							stream << "MISSED";

						stream << std::endl;
					}

					WriteFunctions(stream, *structure);

					stream << "};\n\n";
				}
			}

			static void WriteObjectSizeAsserts(std::ostream& stream, const std::vector<Reflection::Struct*>& structures)
			{
				for (const auto* structure : structures)
				{
					uint64_t actualSize = static_cast<uint64_t>(structure->maxSize);

					if (structure->size == 1 && structure->maxSize == 0)
						actualSize = 1;

					stream << std::format("static_assert(sizeof({}) == 0x{:04X}); // {} bytes (0x{:06X} - 0x{:06X})", Identifier::Sanitize(structure->cppName), actualSize, structure->maxSize, structure->InheritedSize(), actualSize)
						   << std::endl;
				}
			}

			static void WriteMemberAsserts(std::ostream& stream, const std::vector<Reflection::Struct*>& structures)
			{
				for (const auto* structure : structures)
				{
					const std::string structName = Identifier::Sanitize(structure->cppName);
					std::vector<std::string> usedNames;
					int duplicateCounter = 0;

					for (size_t memberIndex = 0; memberIndex < structure->cookedMembers.size(); memberIndex++)
					{
						const auto& member = structure->CookedMember(memberIndex);

						std::string name = Identifier::Sanitize(member.name, true);

						if (name.empty())
							name = "noname";

						if (std::ranges::find(usedNames, name) != usedNames.end())
							name += std::to_string(duplicateCounter++);

						name = Identifier::Sanitize(name);
						usedNames.push_back(name);

						if (IsMemberUndefined(member))
							continue;

						stream << std::format("static_assert(offsetof({}, {}) == 0x{:04X});", structName, name, member.offset) << std::endl;
					}
				}
			}

			int featureFlags;
			ExportOptions options;
			std::unordered_map<const Reflection::Struct*, ClassPlan> classPlans;
			const std::unordered_map<std::string, std::string>& originalPackageToMerged;
			std::unordered_set<std::string> unknownTypes;
			std::vector<std::string> allNames;
			int undefinedCount = 0;
		};

		bool WriteBasicType(const Reflection::Database& database, const EngineConfig& config, const bool withRuntime, const std::filesystem::path& path)
		{
			std::ofstream stream(path);
			if (!stream)
			{
				Logger::Log(LogLevel::Error, "SDK GEN", "Failed to open %s", path.string().c_str());
				return false;
			}

			const auto definitions = BasicType::Definitions(config, withRuntime, BasicType::TextSize(database), BasicType::LazyObjectPtrSize(database), BasicType::SoftObjectPtrSize(database), database.HasCompactContainers());
			std::vector<std::string> missingDefinitions = database.UnknownTypes();

			for (const auto& definition : definitions)
			{
				if (const auto it = std::ranges::find(missingDefinitions, definition.name); it != missingDefinitions.end())
					missingDefinitions.erase(it);
			}

			stream << "#pragma once" << std::endl;
			stream << "#include <cstdint>" << std::endl;
			stream << "#include <locale>" << std::endl;
			stream << "#include <string>" << std::endl;

			ExportHelpers::WriteCredits(stream);
			stream << "/// This file contains all definitions of structs that werent defined automatically.\n\n";
			stream << "\n\n";

			if (!missingDefinitions.empty())
				stream << "///\n/// THERE ARE MISSING STRUCTS!! This will result in members having the SDK_UNDEFINED pragma!!!\n///\n\n";

			for (const auto& missingDefinition : missingDefinitions)
			{
				Logger::Log(LogLevel::Warning, "SDK GEN", "WARNING: SDK ERRORS WILL APPEAR!! Missing definition for struct %s!!!", missingDefinition.c_str());
				stream << "//TODO: Define " << missingDefinition << "!\n\n\n";
			}

			for (const auto& definition : definitions)
			{
				stream << "/// Definition for " << definition.name << "\n";
				stream << definition.definition << "\n\n";
			}

			return true;
		}

		bool WriteDecryption(const std::filesystem::path& path, const EngineConfig& config, const RuntimeTarget& runtimeTarget)
		{
			auto memberOffsets = MemberOffsets::Compute(config);
			memberOffsets.ApplyOverrides(config.memberOffsetOverrides);

			const DecryptionWriter::Target target{ "SDKDecryption", "#include <cstring>\n", InProcessMemoryAccess };

			return DecryptionWriter::Write(path, target, memberOffsets, runtimeTarget.decryption);
		}

		bool WriteOffsets(const std::filesystem::path& path, const EngineConfig& config, const RuntimeTarget& runtimeTarget)
		{
			std::ofstream stream(path);
			if (!stream)
			{
				Logger::Log(LogLevel::Error, "SDK GEN", "Failed to open %s", path.string().c_str());
				return false;
			}

			auto memberOffsets = MemberOffsets::Compute(config);
			memberOffsets.ApplyOverrides(config.memberOffsetOverrides);

			const auto& objectArray = config.objectArray;
			const auto& namePool = config.namePool;

			const auto boolText = [](const bool value) { return value ? "true" : "false"; };

			constexpr std::array poolKindNames{ "Pool", "LegacyFlat", "LegacyChunked", "LegacyChunkTable", "LegacyOffsets" };

			stream << "#pragma once\n\n";
			stream << "#include <cstdint>\n\n";
			stream << "namespace Offsets\n{\n";
			stream << std::format("\tinline constexpr uintptr_t GObjects = 0x{:X};\n", runtimeTarget.gObjectsRva);
			stream << std::format("\tinline constexpr uintptr_t GNames = 0x{:X};\n", runtimeTarget.gNamesRva);
			stream << std::format("\tinline constexpr uintptr_t GWorld = 0x{:X};\n", runtimeTarget.gWorldRva);
			stream << std::format("\tinline constexpr uintptr_t GEngine = 0x{:X};\n", runtimeTarget.gEngineRva);
			stream << std::format("\tinline constexpr uintptr_t WorldSignificanceManagers = 0x{:X};\n", runtimeTarget.worldSignificanceManagersRva);
			stream << std::format("\tinline constexpr int ProcessEventIndex = {};\n", ExportHelpers::SignedHex(runtimeTarget.processEventIndex));
			stream << std::format("\tinline constexpr uintptr_t ProcessEvent = 0x{:X};\n", runtimeTarget.processEventRva);
			stream << std::format("\tinline constexpr uintptr_t DrawTransition = 0x{:X};\n", runtimeTarget.drawTransitionRva);
			stream << std::format("\tinline constexpr int DrawTransitionIndex = {};\n\n", ExportHelpers::SignedHex(runtimeTarget.drawTransitionIndex));
			stream << std::format("\tinline constexpr const char* GObjectsModule = \"{}\";\n", runtimeTarget.gObjectsModule);
			stream << std::format("\tinline constexpr const char* GNamesModule = \"{}\";\n", runtimeTarget.gNamesModule);
			stream << std::format("\tinline constexpr const char* GWorldModule = \"{}\";\n", runtimeTarget.gWorldModule);
			stream << std::format("\tinline constexpr const char* GEngineModule = \"{}\";\n", runtimeTarget.gEngineModule);
			stream << std::format("\tinline constexpr const char* WorldSignificanceManagersModule = \"{}\";\n", runtimeTarget.worldSignificanceManagersModule);
			stream << std::format("\tinline constexpr const char* ProcessEventModule = \"{}\";\n", runtimeTarget.processEventModule);
			stream << std::format("\tinline constexpr const char* DrawTransitionModule = \"{}\";\n\n", runtimeTarget.drawTransitionModule);

			stream << "\tnamespace ObjectArray\n\t{\n";
			stream << std::format("\t\tinline constexpr bool Chunked = {};\n", boolText(objectArray.chunked));
			stream << std::format("\t\tinline constexpr bool InlineChunks = {};\n", boolText(objectArray.inlineChunks));
			stream << std::format("\t\tinline constexpr int ObjectsOffset = {};\n", ExportHelpers::SignedHex(objectArray.objectsOffset));
			stream << std::format("\t\tinline constexpr int NumElementsOffset = {};\n", ExportHelpers::SignedHex(objectArray.numElementsOffset));
			stream << std::format("\t\tinline constexpr int ElementsPerChunk = {};\n", ExportHelpers::SignedHex(objectArray.elementsPerChunk));
			stream << std::format("\t\tinline constexpr int ItemStride = {};\n", ExportHelpers::SignedHex(objectArray.itemStride));
			stream << std::format("\t\tinline constexpr int ObjectPointerOffset = {};\n", ExportHelpers::SignedHex(objectArray.objectPointerOffset));
			stream << std::format("\t\tinline constexpr bool PackedItems = {};\n", boolText(objectArray.packedItems));
			stream << std::format("\t\tinline constexpr uintptr_t ChunkPadding = 0x{:X};\n", objectArray.chunkPadding);
			stream << std::format("\t\tinline constexpr uintptr_t PointerXorKey = 0x{:X};\n", objectArray.pointerXorKey);
			stream << "\t}\n\n";

			stream << "\tnamespace NamePool\n\t{\n";
			stream << "\t\tenum class Kind\n\t\t{\n\t\t\tPool,\n\t\t\tLegacyFlat,\n\t\t\tLegacyChunked,\n\t\t\tLegacyChunkTable,\n\t\t\tLegacyOffsets,\n\t\t};\n\n";
			stream << std::format("\t\tinline constexpr Kind PoolKind = Kind::{};\n", poolKindNames[static_cast<size_t>(namePool.kind)]);
			stream << std::format("\t\tinline constexpr int BlocksOffset = {};\n", ExportHelpers::SignedHex(namePool.blocksOffset));
			stream << std::format("\t\tinline constexpr int EntryHeaderOffset = {};\n", ExportHelpers::SignedHex(namePool.entryHeaderOffset));
			stream << std::format("\t\tinline constexpr int LengthShift = {};\n", namePool.lengthShift);
			stream << std::format("\t\tinline constexpr int EntryStride = {};\n", namePool.entryStride);
			stream << std::format("\t\tinline constexpr int BlockBits = {};\n", namePool.blockBits);
			stream << std::format("\t\tinline constexpr int LegacyChunksOffset = {};\n", ExportHelpers::SignedHex(namePool.legacyChunksOffset));
			stream << std::format("\t\tinline constexpr int LegacyNameOffset = {};\n", ExportHelpers::SignedHex(namePool.legacyNameOffset));
			stream << std::format("\t\tinline constexpr int LegacyHardcodedNames = {};\n", namePool.legacyHardcodedNames);
			stream << "\t}\n\n";

			stream << "\tnamespace Name\n\t{\n";
			stream << std::format("\t\tinline constexpr int ComparisonIndex = {};\n", ExportHelpers::SignedHex(memberOffsets.name.comparisonIndex));
			stream << std::format("\t\tinline constexpr int Number = {};\n", ExportHelpers::SignedHex(memberOffsets.name.DecodedNumberOffset()));
			stream << std::format("\t\tinline constexpr int DisplayIndex = {};\n", ExportHelpers::SignedHex(memberOffsets.name.displayIndex));
			stream << std::format("\t\tinline constexpr int Size = {};\n", memberOffsets.name.record.size);
			stream << "\t}\n\n";

			stream << "\tnamespace Object\n\t{\n";
			stream << std::format("\t\tinline constexpr int Class = {};\n", ExportHelpers::SignedHex(memberOffsets.object.classPrivate));
			stream << std::format("\t\tinline constexpr int Name = {};\n", ExportHelpers::SignedHex(memberOffsets.object.namePrivate));
			stream << std::format("\t\tinline constexpr int Outer = {};\n", ExportHelpers::SignedHex(memberOffsets.object.outerPrivate));
			stream << "\t}\n\n";

			stream << "\tnamespace Struct\n\t{\n";
			stream << std::format("\t\tinline constexpr int SuperStruct = {};\n", ExportHelpers::SignedHex(memberOffsets.structure.superStruct));
			stream << "\t}\n";
			stream << "}\n";

			return true;
		}
	}

	std::string OutputFolderName(const int featureFlags)
	{
		return featureFlags & FeatureFlags::Sdk::FunctionBodies ? "InternalSDK" : "SDK";
	}

	RuntimeTarget ResolveRuntimeTarget(const EngineConfig& config, Engine* engine)
	{
		const Process* process = engine ? &engine->GetProcess() : nullptr;

		RuntimeTarget runtimeTarget;
		runtimeTarget.gObjectsRva = Engine::ResolveRva(config, process, "GObjects");
		runtimeTarget.gNamesRva = Engine::ResolveRva(config, process, "GNames");
		runtimeTarget.gWorldRva = Engine::ResolveRva(config, process, "GWorld");
		runtimeTarget.gEngineRva = Engine::ResolveRva(config, process, "GEngine");
		runtimeTarget.worldSignificanceManagersRva = Engine::ResolveRva(config, process, "WorldSignificanceManagers");
		runtimeTarget.processEventIndex = engine ? engine->ProcessEventIndex() : config.processEventIndex;
		runtimeTarget.processEventRva = Engine::ResolveRva(config, process, "ProcessEvent");
		runtimeTarget.drawTransitionRva = Engine::ResolveRva(config, process, "DrawTransition");
		runtimeTarget.drawTransitionIndex = config.drawTransitionIndex;

		const auto moduleOf = [&config](const std::string& name)
		{
			const auto* offset = config.FindOffset(name);

			return offset ? offset->module : std::string();
		};

		runtimeTarget.gObjectsModule = moduleOf("GObjects");
		runtimeTarget.gNamesModule = moduleOf("GNames");
		runtimeTarget.gWorldModule = moduleOf("GWorld");
		runtimeTarget.gEngineModule = moduleOf("GEngine");
		runtimeTarget.worldSignificanceManagersModule = moduleOf("WorldSignificanceManagers");
		runtimeTarget.processEventModule = moduleOf("ProcessEvent");
		runtimeTarget.drawTransitionModule = moduleOf("DrawTransition");

		return runtimeTarget;
	}

	bool Generate(
		const Reflection::Database& database, const EngineConfig& config, const std::filesystem::path& outputDirectory, const int featureFlags, const RuntimeTarget& runtimeTarget, const ExportOptions& options, DumpProgress& progress)
	{
		Logger::Log(LogLevel::Info, "SDK GEN", "Baking SDK...");

		const auto sdkRoot = outputDirectory / OutputFolderName(featureFlags);
		const auto packageDirectory = sdkRoot / "SDK";

		if (!ExportHelpers::PrepareDirectory(sdkRoot, "SDK GEN") || !ExportHelpers::PrepareDirectory(packageDirectory, "SDK GEN"))
			return false;

		const bool isInternal = featureFlags & FeatureFlags::Sdk::FunctionBodies;

		if (isInternal &&
			(!ExportHelpers::WriteTemplate(sdkRoot, SdkTemplate::Files(), "SDK GEN") || !WriteOffsets(packageDirectory / "Offsets.h", config, runtimeTarget) || !WriteDecryption(packageDirectory / "Decryption.h", config, runtimeTarget)))
			return false;

		std::ofstream masterHeader(sdkRoot / "SDK.h");
		if (!masterHeader)
		{
			Logger::Log(LogLevel::Error, "SDK GEN", "Failed to open %s", (sdkRoot / "SDK.h").string().c_str());
			return false;
		}

		masterHeader << MasterHeaderPreamble;

		if (isInternal)
			masterHeader << "#include \"SDK/Offsets.h\"\n" << std::endl;

		std::vector<PackageSorter::MergedPackage> mergedPackages;
		const auto sortedPackages = PackageSorter::Sort(database, mergedPackages, progress);

		if (progress.IsCancelled())
			return false;

		std::unordered_map<std::string, std::string> originalPackageToMerged;
		for (const auto& merged : mergedPackages)
		{
			for (const auto* sourcePackage : merged.mergedPackages)
				originalPackageToMerged.emplace(sourcePackage->packageName, merged.package.packageName);
		}

		Logger::Log(LogLevel::Debug, "SDK GEN", "------sorted packages------");
		for (const auto* merged : sortedPackages)
			Logger::Log(LogLevel::Debug, "SDK GEN", "%s", merged->package.packageName.c_str());
		Logger::Log(LogLevel::Debug, "SDK GEN", "---------------------------");

		progress.Begin(static_cast<int64_t>(sortedPackages.size()));

		PackageWriter writer(database, featureFlags, options, originalPackageToMerged);

		for (const auto* merged : sortedPackages)
		{
			if (progress.IsCancelled())
				return false;

			const auto& packageName = merged->package.packageName;

			if (const auto comment = PackageSorter::MergedPackageComment(*merged); !comment.empty())
				masterHeader << comment << std::endl;

			Logger::Log(LogLevel::Info, "SDK GEN", "Baking package %s", packageName.c_str());

			masterHeader << "#include \"SDK/" + packageName + ".h\"" << std::endl;

			if (merged->package.packageName == "BasicType")
			{
				if (!WriteBasicType(database, config, isInternal, packageDirectory / "BasicType.h"))
					return false;
			}
			else
			{
				std::ofstream packageStream(packageDirectory / (packageName + ".h"));
				ExportHelpers::WriteCredits(packageStream);
				writer.Write(packageStream, merged->package);

				if (isInternal && writer.HasCallableCode(merged->package))
				{
					std::ofstream parametersStream(packageDirectory / (packageName + "_parameters.h"));
					ExportHelpers::WriteCredits(parametersStream);
					writer.WriteParameters(parametersStream, merged->package);

					std::ofstream sourceStream(packageDirectory / (packageName + ".cpp"));
					ExportHelpers::WriteCredits(sourceStream);
					writer.WriteSource(sourceStream, merged->package, packageName);
				}
			}

			progress.Advance();
		}

		progress.Finish();
		return true;
	}

	bool GeneratePackage(const Reflection::Database& database, const Reflection::Package& package, const std::filesystem::path& outputDirectory, const ExportOptions& options)
	{
		const auto path = outputDirectory / (package.packageName + ".h");

		std::ofstream stream(path);
		if (!stream)
		{
			Logger::Log(LogLevel::Error, "PACKAGE", "Failed to open %s", path.string().c_str());
			return false;
		}

		ExportHelpers::WriteCredits(stream);
		stream << "/// Package " + package.packageName << ".\n\n";

		const std::unordered_map<std::string, std::string> noMergedPackages;

		PackageWriter writer(database, FeatureFlags::Sdk::Stable, options, noMergedPackages);
		writer.Write(stream, package);

		Logger::Log(LogLevel::Info, "PACKAGE", "Saved Package %s to disk!", package.packageName.c_str());
		return true;
	}
}
