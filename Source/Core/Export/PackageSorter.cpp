#include "Core/Export/PackageSorter.hpp"

#include "Core/Base/Logger.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <unordered_map>

namespace PackageSorter
{
	namespace
	{
		constexpr size_t maximumPackageNameLength = 100;

		bool IsByValueStructKind(const PropertyKind kind)
		{
			return kind != PropertyKind::ObjectProperty && kind != PropertyKind::ClassProperty;
		}

		Reflection::Struct* StructOf(const Reflection::TypeInfo* info)
		{
			if (!info)
				return nullptr;

			if (info->kind != Reflection::TypeKind::Class && info->kind != Reflection::TypeKind::Struct)
				return nullptr;

			return info->structure;
		}

		struct ComponentSearch
		{
			const std::vector<std::vector<size_t>>& dependencies;
			std::vector<int> discoveryOrder;
			std::vector<int> lowestReachable;
			std::vector<bool> onStack;
			std::vector<size_t> stack;
			std::vector<size_t> componentOf;
			std::vector<std::vector<size_t>> components;
			int nextDiscovery = 0;
		};

		void FindComponent(ComponentSearch& search, const size_t packageIndex)
		{
			search.discoveryOrder[packageIndex] = search.nextDiscovery;
			search.lowestReachable[packageIndex] = search.nextDiscovery;
			search.nextDiscovery++;

			search.stack.push_back(packageIndex);
			search.onStack[packageIndex] = true;

			for (const size_t dependencyIndex : search.dependencies[packageIndex])
			{
				if (search.discoveryOrder[dependencyIndex] < 0)
				{
					FindComponent(search, dependencyIndex);
					search.lowestReachable[packageIndex] = std::min(search.lowestReachable[packageIndex], search.lowestReachable[dependencyIndex]);
				}
				else if (search.onStack[dependencyIndex])
				{
					search.lowestReachable[packageIndex] = std::min(search.lowestReachable[packageIndex], search.discoveryOrder[dependencyIndex]);
				}
			}

			if (search.lowestReachable[packageIndex] != search.discoveryOrder[packageIndex])
				return;

			std::vector<size_t> component;
			size_t memberIndex = 0;

			do
			{
				memberIndex = search.stack.back();
				search.stack.pop_back();
				search.onStack[memberIndex] = false;

				search.componentOf[memberIndex] = search.components.size();
				component.push_back(memberIndex);
			} while (memberIndex != packageIndex);

			std::ranges::sort(component);
			search.components.push_back(std::move(component));
		}

		MergedPackage MergeComponent(const std::vector<MergedPackage>& packages, const std::vector<size_t>& component, const int index)
		{
			MergedPackage merged;
			merged.package.index = index;
			merged.package.packageName = "merged";

			for (const size_t packageIndex : component)
			{
				const auto& sourcePackage = packages[packageIndex];

				merged.mergedPackages.insert(merged.mergedPackages.end(), sourcePackage.mergedPackages.begin(), sourcePackage.mergedPackages.end());
				merged.package.packageName += "_" + sourcePackage.package.packageName;

				merged.package.enums.insert(merged.package.enums.end(), sourcePackage.package.enums.begin(), sourcePackage.package.enums.end());
				merged.package.combinedStructsAndClasses.insert(merged.package.combinedStructsAndClasses.end(), sourcePackage.package.combinedStructsAndClasses.begin(), sourcePackage.package.combinedStructsAndClasses.end());
			}

			if (merged.package.packageName.size() > maximumPackageNameLength)
			{
				const auto* largestPackage = *std::ranges::max_element(merged.mergedPackages, {}, [](const Reflection::Package* package) { return package->structs.size() + package->classes.size(); });

				merged.package.packageName = std::format("merged_{}_and_{}_more", largestPackage->packageName, merged.mergedPackages.size() - 1);
			}

			for (const size_t packageIndex : component)
			{
				for (auto* dependencyPackage : packages[packageIndex].package.dependencyPackages)
				{
					if (std::ranges::find(merged.mergedPackages, dependencyPackage) == merged.mergedPackages.end())
						merged.package.dependencyPackages.insert(dependencyPackage);
				}
			}

			return merged;
		}

		bool MergePackages(std::vector<MergedPackage>& mergedPackages, DumpProgress& progress)
		{
			Logger::Log(LogLevel::Info, "SORTER", "Merging packages...");

			std::unordered_map<const Reflection::Package*, size_t> packageIndices;

			for (size_t packageIndex = 0; packageIndex < mergedPackages.size(); packageIndex++)
				packageIndices.emplace(mergedPackages[packageIndex].mergedPackages.front(), packageIndex);

			std::vector<std::vector<size_t>> dependencies(mergedPackages.size());

			for (size_t packageIndex = 0; packageIndex < mergedPackages.size(); packageIndex++)
			{
				for (const auto* dependencyPackage : mergedPackages[packageIndex].package.dependencyPackages)
				{
					const auto found = packageIndices.find(dependencyPackage);

					if (found != packageIndices.end() && found->second != packageIndex)
						dependencies[packageIndex].push_back(found->second);
				}
			}

			ComponentSearch search{
				dependencies,
				std::vector<int>(mergedPackages.size(), -1),
				std::vector<int>(mergedPackages.size(), 0),
				std::vector<bool>(mergedPackages.size(), false),
				{},
				std::vector<size_t>(mergedPackages.size(), 0),
				{},
				0,
			};

			progress.Begin(static_cast<int64_t>(mergedPackages.size()));

			for (size_t packageIndex = 0; packageIndex < mergedPackages.size(); packageIndex++)
			{
				if (progress.IsCancelled())
					return false;

				if (search.discoveryOrder[packageIndex] < 0)
					FindComponent(search, packageIndex);

				progress.Advance();
			}

			std::vector<MergedPackage> result;
			result.reserve(search.components.size());

			for (size_t packageIndex = 0; packageIndex < mergedPackages.size(); packageIndex++)
			{
				const auto& component = search.components[search.componentOf[packageIndex]];

				if (component.size() == 1)
				{
					result.push_back(std::move(mergedPackages[packageIndex]));
					continue;
				}

				if (component.front() != packageIndex)
					continue;

				auto merged = MergeComponent(mergedPackages, component, static_cast<int>(mergedPackages.size() + 100 + result.size()));

				Logger::Log(LogLevel::Info, "SORTER", "Merged %zu packages with cyclic imports into %s", component.size(), merged.package.packageName.c_str());

				result.push_back(std::move(merged));
			}

			mergedPackages = std::move(result);

			return true;
		}

		bool ReorderStructs(std::vector<MergedPackage>& mergedPackages, DumpProgress& progress)
		{
			Logger::Log(LogLevel::Info, "SORTER", "Reordering structs");

			bool didReordering = false;
			int iteration = 0;

			do
			{
				if (progress.IsCancelled())
					return false;

				progress.Begin(static_cast<int64_t>(mergedPackages.size()));
				Logger::Log(LogLevel::Info, "SORTER", "%d", iteration++);
				didReordering = false;

				for (auto& [sourcePackages, package] : mergedPackages)
				{
					std::vector<Reflection::Struct*> orderedStructs;

					for (auto* item : package.combinedStructsAndClasses)
					{
						if (std::ranges::find(orderedStructs, item) == orderedStructs.end())
							orderedStructs.push_back(item);

						auto currentIt = std::ranges::find(orderedStructs, item);

						auto fixOrder = [&](Reflection::Struct* neededStruct)
						{
							if (std::ranges::find(sourcePackages, neededStruct->owningPackage) == sourcePackages.end())
								return;

							const auto neededIt = std::ranges::find(orderedStructs, neededStruct);

							if (neededIt <= currentIt)
								return;

							didReordering = true;

							if (neededIt == orderedStructs.end())
							{
								Logger::Log(LogLevel::Debug, "SORTER", "%d - %s: added %s before %s", iteration, package.packageName.c_str(), neededStruct->cppName.c_str(), (*currentIt)->cppName.c_str());

								orderedStructs.insert(currentIt, neededStruct);
								currentIt = std::ranges::find(orderedStructs, item);

								return;
							}

							auto* movedStruct = *neededIt;

							Logger::Log(LogLevel::Debug, "SORTER", "%d - %s: added %s before %s", iteration, package.packageName.c_str(), movedStruct->cppName.c_str(), (*currentIt)->cppName.c_str());

							orderedStructs.erase(neededIt);
							orderedStructs.insert(currentIt, movedStruct);
							currentIt = std::ranges::find(orderedStructs, item);
						};

						if (item->inherited)
							fixOrder(item->supers[0]);

						for (size_t memberIndex = 0; memberIndex < item->cookedMembers.size(); memberIndex++)
						{
							const auto& member = item->CookedMember(memberIndex);

							if (!member.type.clickable || !IsByValueStructKind(member.type.kind) || !member.type.info)
								continue;

							if (auto* memberStruct = StructOf(member.type.info))
								fixOrder(memberStruct);

							if (member.type.IsDelegate())
								continue;

							for (const auto& subType : member.type.subTypes)
							{
								if (!subType.info || !IsByValueStructKind(subType.kind))
									continue;

								if (auto* subStruct = StructOf(subType.info))
									fixOrder(subStruct);
							}
						}
					}

					package.combinedStructsAndClasses = std::move(orderedStructs);

					progress.Advance();
				}
			} while (didReordering);

			return true;
		}

		enum class VisitState
		{
			Unvisited,
			Visiting,
			Done,
		};

		struct PackageGraph
		{
			std::vector<MergedPackage>& packages;
			std::vector<std::vector<size_t>> dependencies;
			std::vector<VisitState> states;
			std::vector<MergedPackage*> orderedPackages;
			std::vector<std::string> cyclicImports;
		};

		void VisitPackage(PackageGraph& graph, const size_t packageIndex)
		{
			graph.states[packageIndex] = VisitState::Visiting;

			for (const size_t dependencyIndex : graph.dependencies[packageIndex])
			{
				if (graph.states[dependencyIndex] == VisitState::Unvisited)
				{
					VisitPackage(graph, dependencyIndex);
					continue;
				}

				if (graph.states[dependencyIndex] == VisitState::Visiting)
				{
					graph.cyclicImports.push_back(graph.packages[packageIndex].package.packageName + " -> " + graph.packages[dependencyIndex].package.packageName);
				}
			}

			graph.states[packageIndex] = VisitState::Done;
			graph.orderedPackages.push_back(&graph.packages[packageIndex]);
		}

		std::vector<MergedPackage*> ReorderPackages(std::vector<MergedPackage>& mergedPackages, DumpProgress& progress)
		{
			Logger::Log(LogLevel::Info, "MDK GEN", "Reordering packages");

			std::unordered_map<const Reflection::Package*, size_t> owningPackages;

			for (size_t packageIndex = 0; packageIndex < mergedPackages.size(); packageIndex++)
			{
				for (const auto* sourcePackage : mergedPackages[packageIndex].mergedPackages)
					owningPackages.emplace(sourcePackage, packageIndex);
			}

			PackageGraph graph{ mergedPackages, std::vector<std::vector<size_t>>(mergedPackages.size()), std::vector<VisitState>(mergedPackages.size(), VisitState::Unvisited), {}, {} };

			for (size_t packageIndex = 0; packageIndex < mergedPackages.size(); packageIndex++)
			{
				auto& dependencies = graph.dependencies[packageIndex];

				for (const auto* dependencyPackage : mergedPackages[packageIndex].package.dependencyPackages)
				{
					const auto owner = owningPackages.find(dependencyPackage);

					if (owner == owningPackages.end() || owner->second == packageIndex)
						continue;

					if (std::ranges::find(dependencies, owner->second) == dependencies.end())
						dependencies.push_back(owner->second);
				}
			}

			graph.orderedPackages.reserve(mergedPackages.size());
			progress.Begin(static_cast<int64_t>(mergedPackages.size()));

			for (size_t packageIndex = 0; packageIndex < mergedPackages.size(); packageIndex++)
			{
				if (progress.IsCancelled())
					return {};

				if (graph.states[packageIndex] == VisitState::Unvisited)
					VisitPackage(graph, packageIndex);

				progress.Advance();
			}

			for (const auto& cyclicImport : graph.cyclicImports)
				Logger::Log(LogLevel::Error, "MDK GEN", "Cyclic package import %s, the dependency is included after its user", cyclicImport.c_str());

			progress.Finish();

			return graph.orderedPackages;
		}
	}

	std::vector<MergedPackage*> Sort(const Reflection::Database& database, std::vector<MergedPackage>& mergedPackages, DumpProgress& progress)
	{
		mergedPackages.clear();
		mergedPackages.reserve(database.Packages().size());

		for (const auto& package : database.Packages())
			mergedPackages.push_back(MergedPackage{ { &package }, package });

		if (!MergePackages(mergedPackages, progress))
			return {};

		if (!ReorderStructs(mergedPackages, progress))
			return {};

		return ReorderPackages(mergedPackages, progress);
	}

	std::string MergedPackageComment(const MergedPackage& merged)
	{
		if (merged.mergedPackages.size() < 2)
			return {};

		std::string packageNames;

		for (const auto* package : merged.mergedPackages)
			packageNames += (packageNames.empty() ? "" : ", ") + package->packageName;

		return std::format("// {} holds the packages that depend on each other: {}", merged.package.packageName, packageNames);
	}
}
