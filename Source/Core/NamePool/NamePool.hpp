#pragma once

#include "Core/Engine/Decryption.hpp"
#include "Core/NamePool/FName.hpp"
#include "Core/NamePool/NameMap.hpp"
#include "Core/NamePool/NamePoolLayout.hpp"
#include "Core/System/Process.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

class NamePool
{
public:
	NamePool(const Process& process, uint64_t address, const NamePoolLayout& layout, bool casePreservingName, const Decryption* decryption = nullptr, std::shared_ptr<const NameMap> nameMap = nullptr);

	[[nodiscard]] const std::string& Resolve(uint32_t index);

	[[nodiscard]] std::string ToString(const FName& name);

	void ClearCache();

	[[nodiscard]] const std::unordered_map<uint32_t, std::string>& CachedNames() const { return cache; }

private:
	[[nodiscard]] std::string ReadPoolEntry(uint32_t index) const;

	[[nodiscard]] std::string ReadLegacyEntry(uint32_t index) const;

	[[nodiscard]] uint64_t OffsetPoolEntry(uint64_t poolPointerAddress, uint32_t index) const;

	[[nodiscard]] uint64_t ReadPointer(DecryptionPoint point, uint64_t pointerAddress) const;

	[[nodiscard]] uint64_t EntryAddress(uint64_t defaultEntry, uint32_t index) const;

	[[nodiscard]] std::string DecryptCharacters(std::string bytes, bool wide) const;

	[[nodiscard]] std::string DecryptName(std::string bytes, uint32_t index) const;

	const Process& process;
	uint64_t address = 0;
	NamePoolLayout layout;
	bool casePreservingName = false;
	const Decryption* decryption = nullptr;
	std::shared_ptr<const NameMap> nameMap;
	std::unordered_map<uint32_t, std::string> cache;
};
