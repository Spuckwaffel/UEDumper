#pragma once

#include "Core/Engine/EngineConfig.hpp"
#include "Core/Layout/ClassOffsets.hpp"
#include "Core/Layout/EnumOffsets.hpp"
#include "Core/Layout/FieldOffsets.hpp"
#include "Core/Layout/FunctionOffsets.hpp"
#include "Core/Layout/NameOffsets.hpp"
#include "Core/Layout/ObjectOffsets.hpp"
#include "Core/Layout/PropertyOffsets.hpp"
#include "Core/Layout/StructOffsets.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct MemberOffsets
{
	NameOffsets name;
	ObjectOffsets object;
	UFieldOffsets field;
	EnumOffsets enumeration;
	StructOffsets structure;
	FunctionOffsets function;
	ClassOffsets classOffsets;
	FFieldClassOffsets fieldClass;
	FFieldOffsets ffield;
	PropertyFamilyOffsets uProperties;
	PropertyFamilyOffsets fProperties;

	static MemberOffsets Compute(const EngineConfig& config);

	void ForEach(const std::function<void(std::string_view className, std::string_view memberName, int& offset)>& visit);

	std::vector<std::string> ApplyOverrides(const std::map<std::string, int>& overrides);
};
