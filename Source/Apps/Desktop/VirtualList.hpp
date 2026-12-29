#pragma once

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Types.h>

#include <cstddef>

class VirtualList
{
public:
	VirtualList(Rml::String elementId, float rowHeight);

	void Bind(Rml::DataModelConstructor& constructor, const Rml::String& topSpacerName, const Rml::String& bottomSpacerName);

	bool Update(size_t rowCount);

	void ScrollToEnd();

	[[nodiscard]] size_t First() const { return first; }

	[[nodiscard]] size_t Last() const { return last; }

private:
	Rml::String elementId;
	float rowHeight = 0.0f;
	Rml::String topSpacerName;
	Rml::String bottomSpacerName;
	Rml::String topSpacer = "0dp";
	Rml::String bottomSpacer = "0dp";
	size_t first = 0;
	size_t last = 0;
	size_t knownRowCount = 0;
	bool scrollToEndPending = false;
};
