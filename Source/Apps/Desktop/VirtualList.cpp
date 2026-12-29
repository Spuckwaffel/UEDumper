#include "Apps/Desktop/VirtualList.hpp"

#include "Apps/Desktop/Interface.hpp"
#include "Apps/Desktop/State.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace
{
	constexpr size_t overscanRows = 8;
	constexpr size_t fallbackVisibleRows = 40;
}

VirtualList::VirtualList(Rml::String elementId, const float rowHeight) : elementId(std::move(elementId)), rowHeight(rowHeight) {}

void VirtualList::Bind(Rml::DataModelConstructor& constructor, const Rml::String& topName, const Rml::String& bottomName)
{
	topSpacerName = topName;
	bottomSpacerName = bottomName;

	constructor.Bind(topSpacerName, &topSpacer);
	constructor.Bind(bottomSpacerName, &bottomSpacer);
}

bool VirtualList::Update(const size_t rowCount)
{
	auto* document = Interface::GetDocument();
	auto* element = document ? document->GetElementById(elementId) : nullptr;

	const bool hasViewport = element && element->GetClientHeight() > 0.0f;
	const float rowPixels = rowHeight * Interface::GetContext()->GetDensityIndependentPixelRatio();

	const size_t visibleRows = hasViewport ? static_cast<size_t>(std::ceil(element->GetClientHeight() / rowPixels)) : fallbackVisibleRows;

	size_t newFirst = 0;
	size_t newLast = std::min(rowCount, visibleRows + overscanRows);

	if (scrollToEndPending)
	{
		newLast = rowCount;
		newFirst = rowCount > visibleRows + overscanRows ? rowCount - visibleRows - overscanRows : 0;

		if (hasViewport)
		{
			const bool spacersReady = knownRowCount == rowCount && first == newFirst && last == newLast;

			element->SetScrollTop(element->GetScrollHeight());

			if (spacersReady)
				scrollToEndPending = false;
		}
	}
	else if (hasViewport)
	{
		const auto firstVisible = static_cast<size_t>(std::max(0.0f, std::floor(element->GetScrollTop() / rowPixels)));

		newFirst = std::min(rowCount, firstVisible > overscanRows ? firstVisible - overscanRows : 0);
		newLast = std::min(rowCount, firstVisible + visibleRows + overscanRows);
	}

	if (newFirst == first && newLast == last && rowCount == knownRowCount)
		return false;

	first = newFirst;
	last = newLast;
	knownRowCount = rowCount;

	topSpacer = std::format("{}dp", static_cast<float>(first) * rowHeight);
	bottomSpacer = std::format("{}dp", static_cast<float>(rowCount - last) * rowHeight);

	State::Dirty(topSpacerName);
	State::Dirty(bottomSpacerName);

	return true;
}

void VirtualList::ScrollToEnd()
{
	scrollToEndPending = true;
}
