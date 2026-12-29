#include "Script/Export/ExportTargets.hpp"

#include "Core/Engine/Engine.hpp"
#include "Script/Export/DecryptionExporter.hpp"

namespace ExportTargets
{
	std::expected<MdkGenerator::TestTarget, std::string> Mdk(const EngineConfig& config, const Process* process, const std::filesystem::path& configDirectory, const Language language)
	{
		MdkGenerator::TestTarget testTarget;

		if (process)
			testTarget.processName = process->Name();

		testTarget.gWorldRva = Engine::ResolveRva(config, process, "GWorld");
		testTarget.gEngineRva = Engine::ResolveRva(config, process, "GEngine");
		testTarget.gObjectsRva = Engine::ResolveRva(config, process, "GObjects");
		testTarget.gNamesRva = Engine::ResolveRva(config, process, "GNames");
		testTarget.worldSignificanceManagersRva = Engine::ResolveRva(config, process, "WorldSignificanceManagers");

		const auto moduleOf = [&config](const std::string& name)
		{
			const auto* offset = config.FindOffset(name);

			return offset ? offset->module : std::string();
		};

		testTarget.gWorldModule = moduleOf("GWorld");
		testTarget.gEngineModule = moduleOf("GEngine");
		testTarget.gObjectsModule = moduleOf("GObjects");
		testTarget.gNamesModule = moduleOf("GNames");
		testTarget.worldSignificanceManagersModule = moduleOf("WorldSignificanceManagers");

		auto decryption = DecryptionExporter::TranslateForConfig(config, configDirectory, language);

		if (!decryption)
			return std::unexpected(decryption.error());

		testTarget.decryption = std::move(*decryption);

		return testTarget;
	}

	std::expected<SdkGenerator::RuntimeTarget, std::string> InternalSdk(const EngineConfig& config, Engine* engine, const std::filesystem::path& configDirectory)
	{
		auto runtimeTarget = SdkGenerator::ResolveRuntimeTarget(config, engine);

		auto decryption = DecryptionExporter::TranslateForConfig(config, configDirectory);

		if (!decryption)
			return std::unexpected(decryption.error());

		runtimeTarget.decryption = std::move(*decryption);

		return runtimeTarget;
	}
}
