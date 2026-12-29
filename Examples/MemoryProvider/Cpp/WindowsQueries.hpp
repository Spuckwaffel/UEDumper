#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Backend.hpp"

std::string toUtf8(const wchar_t* wideText);

std::vector<ProcessEntry> runningProcesses();
std::string runningProcessName(std::uint32_t processId);

std::vector<RegionEntry> memoryRegions(void* processHandle);
