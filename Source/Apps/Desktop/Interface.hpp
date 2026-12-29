#pragma once

namespace Rml
{
	class Context;
	class ElementDocument;
}

namespace Interface
{
	bool Initialize();

	void Update();

	void Render();

	void Shutdown();

	Rml::Context* GetContext();

	Rml::ElementDocument* GetDocument();
}
