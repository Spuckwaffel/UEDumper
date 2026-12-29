#include "MDK/MDK.hpp"

void MDKHandler::NewFrame()
{
	currentFrame++;

	if (++framesSinceFlush < framesUntilFlush)
		return;

	std::erase_if(cache, [](const auto& entry)
	              { return entry.second->lastFrame <= flushThreshold; });

	flushThreshold = currentFrame;
	framesSinceFlush = 0;
}

void MDKHandler::SetFlushInterval(const int frames)
{
	framesUntilFlush = std::max(1, frames);
}

void MDKHandler::ClearCache()
{
	cache.clear();
}

size_t MDKHandler::CacheSize()
{
	return cache.size();
}
