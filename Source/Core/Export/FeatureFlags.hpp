#pragma once

namespace FeatureFlags::Sdk
{
	inline constexpr int FunctionBodies = 1 << 0;
	inline constexpr int ForwardDeclarations = 1 << 1;
	inline constexpr int AddIncludes = 1 << 2;
	inline constexpr int StructsBeforeClasses = 1 << 3;

	inline constexpr int Stable = 0;
	inline constexpr int ExperimentalInternal = Stable | FunctionBodies | ForwardDeclarations | AddIncludes | StructsBeforeClasses;
}
