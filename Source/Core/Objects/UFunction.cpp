#include "Core/Objects/UFunction.hpp"

uint64_t UFunction::CustomExec(const std::string_view className) const
{
	const auto* decryption = engine->GetDecryption();
	if (!decryption)
		return 0;

	const auto* hook = decryption->FindExecHook(className);
	if (!hook)
		return 0;

	if (hook->offset >= 0)
		return ReadPointer(hook->offset);

	return hook->lookup(address, engine->Offsets().function.func).value_or(0);
}
