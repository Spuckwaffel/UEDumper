#pragma once

#include "Core/Engine/Engine.hpp"
#include "Core/NamePool/FName.hpp"

#include <cstdint>
#include <string>

class FFieldClass
{
public:
	FFieldClass() = default;

	FFieldClass(Engine* engine, const uint64_t address) : engine(engine), address(address) {}

	explicit operator bool() const { return engine && address; }

	[[nodiscard]] FName Name() const;

	[[nodiscard]] std::string NameString() const;

private:
	Engine* engine = nullptr;
	uint64_t address = 0;
};
