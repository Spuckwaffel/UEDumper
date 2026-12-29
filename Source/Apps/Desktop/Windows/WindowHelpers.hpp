#pragma once

#include <RmlUi/Core/Types.h>
#include <RmlUi/Core/Variant.h>

#include <chrono>
#include <cstddef>
#include <future>

namespace WindowHelpers
{
	[[nodiscard]] inline Rml::String ArgumentString(const Rml::VariantList& arguments, const size_t index)
	{
		return index < arguments.size() ? arguments[index].Get<Rml::String>() : Rml::String();
	}

	[[nodiscard]] inline int ArgumentInt(const Rml::VariantList& arguments, const size_t index)
	{
		return index < arguments.size() ? arguments[index].Get<int>() : -1;
	}

	template <typename Result>
	[[nodiscard]] bool IsReady(const std::future<Result>& job)
	{
		return job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
	}
}
