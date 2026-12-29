#pragma once

#include "Core/Objects/UStruct.hpp"

class UFunction : public UStruct
{
public:
	using UStruct::UStruct;

	[[nodiscard]] uint32_t FunctionFlags() const { return ReadMember<uint32_t>(engine->Offsets().function.functionFlags); }

	[[nodiscard]] uint16_t ParmsSize() const { return ReadMember<uint16_t>(engine->Offsets().function.parmsSize); }

	[[nodiscard]] uint64_t NativeFunction() const { return ReadPointer(engine->Offsets().function.func); }

	[[nodiscard]] uint64_t CustomExec(std::string_view className) const;
};
