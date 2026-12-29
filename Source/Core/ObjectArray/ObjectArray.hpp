#pragma once

#include "Core/Engine/Decryption.hpp"
#include "Core/ObjectArray/ObjectArrayLayout.hpp"
#include "Core/System/Process.hpp"

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

class ObjectArray
{
public:
	static std::expected<ObjectArray, std::string> Read(const Process& process, uint64_t address, const ObjectArrayLayout& layout, const Decryption* decryption = nullptr);

	void Refresh();

	[[nodiscard]] int32_t Count() const { return numElements; }

	[[nodiscard]] uint64_t ObjectAddress(int32_t index) const;

	[[nodiscard]] std::vector<uint64_t> ReadAllObjectAddresses() const;

	[[nodiscard]] static uint64_t ListAddress(const Process& process, uint64_t address, const ObjectArrayLayout& layout);

	[[nodiscard]] static uint64_t DecodeItem(const uint8_t* item, const ObjectArrayLayout& layout);

private:
	ObjectArray(const Process& process, const ObjectArrayLayout& layout, const Decryption* decryption);

	[[nodiscard]] uint64_t Decrypt(DecryptionPoint point, uint64_t value, uint64_t valueAddress) const;

	[[nodiscard]] uint64_t ItemAddress(int32_t index) const;

	[[nodiscard]] uint64_t DefaultItemAddress(int32_t index) const;

	const Process* process = nullptr;
	const Decryption* decryption = nullptr;
	ObjectArrayLayout layout;
	uint64_t address = 0;
	uint64_t objects = 0;
	int32_t numElements = 0;
};
