#include "Apps/Desktop/Windows/ScriptWindow.hpp"

#include "Apps/Desktop/Interface.hpp"
#include "Apps/Desktop/LuaText.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/UiFiles.hpp"
#include "Apps/Desktop/VirtualList.hpp"
#include "Apps/Desktop/Platform/Window.hpp"
#include "Apps/Desktop/Windows/WindowHelpers.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/ElementUtilities.h>
#include <RmlUi/Core/Elements/ElementFormControlTextArea.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/Input.h>
#include <RmlUi/Core/StringUtilities.h>
#include <RmlUi/Core/SystemInterface.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
	using Clock = std::chrono::steady_clock;

	constexpr const char* editorId = "script-editor";
	constexpr const char* folderName = "Scripts";
	constexpr const char* extension = ".lua";
	constexpr const char* indentText = "    ";
	constexpr std::string_view invalidNameCharacters = "/\\:*?\"<>|";
	constexpr size_t indentWidth = 4;
	constexpr float lineHeight = 20.0f;
	constexpr size_t maximumOutputLines = 5000;
	constexpr size_t maximumHistory = 200;
	constexpr auto historyInterval = std::chrono::milliseconds(700);
	constexpr auto fileCheckInterval = std::chrono::seconds(1);
	constexpr size_t visibleSuggestions = 10;
	constexpr size_t maximumSuggestions = 500;
	constexpr float suggestionHeight = 22.0f;
	constexpr float suggestionsWidth = 560.0f;
	constexpr float editorPadding = 8.0f;
	constexpr float editorSidePadding = 10.0f;

	constexpr const char* listFunctionsScript = "for name, value in pairs(_G) do\n"
												"    if type(value) == 'table' and name ~= '_G' then\n"
												"        for key, member in next, value do print(name .. '.' .. tostring(key) .. ' ' .. type(member)) end\n"
												"    end\n"
												"    print(name .. ' ' .. type(value))\n"
												"end\n";

	const std::unordered_map<std::string_view, std::string_view> functionArguments{
		{ "Process.IsAttached", "()" },
		{ "Process.Id", "()" },
		{ "Process.Name", "()" },
		{ "Process.Base", "()" },
		{ "Process.MainModule", "()" },
		{ "Process.Modules", "()" },
		{ "Process.FindModule", "(name)" },
		{ "Process.Regions", "()" },
		{ "Process.ReadBytes", "(address, count)" },
		{ "Process.WriteBytes", "(address, bytes)" },
		{ "Process.ReadString", "(address, maxLength)" },
		{ "Process.ReadWideString", "(address, maxLength)" },
		{ "Process.Threads", "()" },
		{ "Process.ThreadLocalStorage", "(tlsIndex, threadId)" },
		{ "Process.TlsValue", "(slot, threadId)" },
		{ "Process.FindPattern", "(signature, start, size)" },
		{ "Bits.Clmul", "(a, b)" },
		{ "Bits.ClmulHigh", "(a, b)" },
		{ "Bits.Pshufb", "(bytes, control)" },
		{ "Oodle.Decompress", "(bytes, size)" },
		{ "Oodle.IsAvailable", "()" },
		{ "Hex", "(value, width)" },
		{ "Sleep", "(milliseconds)" },
		{ "GetWorld", "()" },
		{ "FindObject", "(path, className)" },
	};

	constexpr std::string_view decryptionPrefix = "Decryption/";

	constexpr const char* processScript = "local module = Process.MainModule()\n"
										  "\n"
										  "print(module.Name, Hex(module.Base), Hex(module.Size))\n";

	constexpr const char* decryptionScript = "Decrypt[\"UObject.ClassPrivate\"] = function(value, address)\n"
											 "    return value\n"
											 "end\n";

	constexpr const char* worldScript = "local world = GetWorld()\n"
										"\n"
										"if world then\n"
										"    print(world:GetPathName())\n"
										"else\n"
										"    print(\"No world is loaded\")\n"
										"end\n";

	struct Snapshot
	{
		std::string text;
		int cursor = 0;
	};

	struct Document
	{
		std::string name;
		std::string text;
		std::string savedText;
		bool usesTabs = false;
		std::filesystem::file_time_type fileTime;
		int cursor = 0;
		int errorLine = 0;
		std::vector<Snapshot> undo;
		std::vector<Snapshot> redo;
		Clock::time_point lastEdit;
	};

	struct FileRow
	{
		Rml::String name;
		Rml::String label;
		Rml::String group;
		Rml::String note;
		bool isSelected = false;

		bool operator==(const FileRow& other) const = default;
	};

	struct LineRow
	{
		int number = 0;
		std::vector<LuaText::Token> tokens;
		bool hasError = false;
	};

	struct OutputRow
	{
		Rml::String text;
		bool isError = false;
	};

	struct SuggestionRow
	{
		Rml::String name;
		Rml::String detail;
		Rml::String origin;
		int index = 0;
		bool isSelected = false;
	};

	struct ScriptRun
	{
		ScriptWindow::Task task;
		std::jthread worker;
		Clock::time_point startTime;
		std::string name;
		std::mutex mutex;
		std::deque<std::string> pendingLines;
		size_t droppedLines = 0;
		std::optional<ScriptResult> result;
	};

	struct NeedsDumpEntry
	{
		std::filesystem::file_time_type fileTime;
		bool needsDump = false;
	};

	ScriptWindow::Handlers handlers;

	std::vector<Document> documents;
	std::vector<std::string> fileNames;
	std::map<std::string, NeedsDumpEntry> needsDumpCache;
	int hiddenScripts = 0;
	bool showsHidden = false;
	std::string selectedName;
	Rml::String previousScreen = "editor";

	std::vector<FileRow> fileRows;
	std::vector<LineRow> lineRows;
	std::vector<std::vector<LuaText::Token>> highlightedLines;
	Rml::String linesTop = "0px";
	Rml::String linesLeft = "0px";
	size_t firstLine = 0;
	size_t visibleLines = 0;
	bool linesChanged = true;

	std::vector<OutputRow> output;
	std::vector<OutputRow> outputRows;
	VirtualList outputList("script-output", 18.0f);
	bool outputChanged = false;

	Rml::String nameDraft;
	Rml::String statusText;
	bool deleteArmed = false;
	bool stopping = false;
	std::optional<int> pendingCursor;
	Clock::time_point nextFileCheck;

	std::unique_ptr<ScriptRun> scriptRun;

	std::vector<ScriptWindow::Suggestion> suggestions;
	std::vector<SuggestionRow> suggestionRows;
	size_t suggestionStart = 0;
	size_t selectedSuggestion = 0;
	size_t firstSuggestion = 0;
	Rml::String suggestionsTop = "0px";
	Rml::String suggestionsLeft = "0px";
	bool ignoresNewline = false;
	bool skipsClosingParenthesis = false;

	std::optional<std::vector<ScriptWindow::Suggestion>> libraryFunctions;

	std::filesystem::path Folder()
	{
		return Window::GetBaseDirectory() / folderName;
	}

	bool IsDecryption(const std::string_view name)
	{
		return name.starts_with(decryptionPrefix);
	}

	std::filesystem::path PathOf(const std::string& name)
	{
		return IsDecryption(name) ? handlers.decryptionFolder / (name.substr(decryptionPrefix.size()) + extension) : Folder() / (name + extension);
	}

	std::string LabelOf(const std::string& name)
	{
		return IsDecryption(name) ? name.substr(name.rfind('/') + 1) : name;
	}

	std::string DecryptionName(const std::filesystem::path& path)
	{
		const auto relativePath = path.lexically_relative(handlers.decryptionFolder);
		const auto location = relativePath.empty() ? path : relativePath;

		return std::string(decryptionPrefix) + (location.parent_path() / location.stem()).generic_string();
	}

	std::string UsedDecryptionName()
	{
		const auto path = handlers.usedDecryption();

		return path.empty() ? std::string() : DecryptionName(path);
	}

	bool NeedsDump(const std::string_view source)
	{
		const auto isGameFunction = [](const LuaText::Token& token) { return token.style == "fn" && (token.text == "GetWorld" || token.text == "FindObject"); };

		return std::ranges::any_of(LuaText::Highlight(source), [&](const auto& line) { return std::ranges::any_of(line, isGameFunction); });
	}

	Document* FindDocument(const std::string& name)
	{
		const auto found = std::ranges::find(documents, name, &Document::name);

		return found != documents.end() ? &*found : nullptr;
	}

	Document* CurrentDocument()
	{
		return FindDocument(selectedName);
	}

	Rml::ElementFormControlTextArea* EditorElement()
	{
		auto* document = Interface::GetDocument();

		return document ? dynamic_cast<Rml::ElementFormControlTextArea*>(document->GetElementById(editorId)) : nullptr;
	}

	bool IsEditorFocused()
	{
		const auto* editor = EditorElement();

		return editor && Interface::GetContext()->GetFocusElement() == editor;
	}

	bool AreSuggestionsFocused()
	{
		auto* focused = Interface::GetContext()->GetFocusElement();

		return focused && focused->Closest(".script-suggestions");
	}

	std::string WithSpaces(const std::string_view source)
	{
		std::string text;

		for (const char character : source)
		{
			if (character == '\t')
				text += indentText;
			else if (character != '\r')
				text += character;
		}

		return text;
	}

	std::string WithTabs(const std::string_view source)
	{
		std::string text;
		size_t position = 0;

		while (position < source.size())
		{
			while (source.substr(position, indentWidth) == indentText)
			{
				text += '\t';
				position += indentWidth;
			}

			const size_t lineEnd = source.find('\n', position);
			const size_t next = lineEnd == std::string_view::npos ? source.size() : lineEnd + 1;

			text += source.substr(position, next - position);
			position = next;
		}

		return text;
	}

	std::optional<std::string> ReadFile(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file)
			return std::nullopt;

		return std::string(std::istreambuf_iterator<char>(file), {});
	}

	void SetText(Document& document, const std::string_view source)
	{
		document.usesTabs = source.contains('\t');
		document.text = WithSpaces(source);
		document.savedText = document.text;
	}

	bool Save(Document& document)
	{
		const auto path = PathOf(document.name);

		std::error_code errorCode;
		std::filesystem::create_directories(path.parent_path(), errorCode);

		std::ofstream file(path, std::ios::binary);
		file << (document.usesTabs ? WithTabs(document.text) : document.text);
		file.close();

		if (!file)
		{
			State::ShowToast("Couldn't write " + State::DisplayPath(path));
			return false;
		}

		document.savedText = document.text;
		document.fileTime = std::filesystem::last_write_time(path, errorCode);

		return true;
	}

	void ScanFolder(const std::filesystem::path& folder, const std::string_view prefix)
	{
		std::error_code errorCode;

		for (const auto& entry : std::filesystem::directory_iterator(folder, errorCode))
		{
			if (entry.is_regular_file(errorCode) && entry.path().extension() == extension)
				fileNames.push_back(std::string(prefix) + entry.path().stem().string());
		}
	}

	void ScanFiles()
	{
		fileNames.clear();

		ScanFolder(Folder(), {});
		ScanFolder(handlers.decryptionFolder, decryptionPrefix);

		const auto usedDecryption = UsedDecryptionName();

		if (!usedDecryption.empty() && !std::ranges::contains(fileNames, usedDecryption) && std::filesystem::exists(PathOf(usedDecryption)))
			fileNames.push_back(usedDecryption);
	}

	bool FileNeedsDump(const std::string& name)
	{
		if (const auto* document = FindDocument(name))
			return NeedsDump(document->text);

		std::error_code errorCode;
		const auto path = PathOf(name);
		const auto fileTime = std::filesystem::last_write_time(path, errorCode);

		auto& entry = needsDumpCache[name];

		if (entry.fileTime != fileTime)
			entry = { fileTime, NeedsDump(ReadFile(path).value_or(std::string())) };

		return entry.needsDump;
	}

	std::vector<std::string> ScriptNames()
	{
		auto names = fileNames;

		for (const auto& document : documents)
		{
			if (!std::ranges::contains(names, document.name))
				names.push_back(document.name);
		}

		std::ranges::sort(names);

		return names;
	}

	bool IsHidden(const std::string& name)
	{
		return !handlers.hasDump() && !IsDecryption(name) && FileNeedsDump(name);
	}

	void AddFileRow(std::vector<FileRow>& rows, const std::string& name, const std::string& usedDecryption)
	{
		const auto* document = FindDocument(name);
		const bool isModified = document && document->text != document->savedText;
		const bool isUsed = !usedDecryption.empty() && name == usedDecryption;

		rows.push_back({ name, LabelOf(name), IsDecryption(name) ? "decryption" : "script", isModified ? "Not saved" : isUsed ? "In use" : "", name == selectedName });
	}

	void AddExampleRows(std::vector<FileRow>& rows, int& hiddenCount)
	{
		for (const auto& file : UiFiles::Files())
		{
			if (!file.path.ends_with(extension))
				continue;

			const auto name = std::string(file.path.substr(0, file.path.size() - std::string_view(extension).size()));
			const bool isHidden = !handlers.hasDump() && !IsDecryption(name) && NeedsDump(file.contents);

			hiddenCount += isHidden ? 1 : 0;

			if (!isHidden || showsHidden)
				rows.push_back({ name, LabelOf(name), IsDecryption(name) ? "decryption_example" : "example" });
		}
	}

	void RefreshFiles()
	{
		const auto usedDecryption = UsedDecryptionName();

		std::vector<FileRow> rows;
		int hiddenCount = 0;

		for (const auto& name : ScriptNames())
		{
			const bool isHidden = name != selectedName && IsHidden(name);

			hiddenCount += isHidden ? 1 : 0;

			if (!isHidden || showsHidden)
				AddFileRow(rows, name, usedDecryption);
		}

		AddExampleRows(rows, hiddenCount);

		if (hiddenCount != hiddenScripts)
		{
			hiddenScripts = hiddenCount;
			State::Dirty("script_hidden");
		}

		if (rows == fileRows)
			return;

		fileRows = std::move(rows);

		State::Dirty("script_files");
		State::Dirty("script_in_use");
	}

	void RefreshSuggestions()
	{
		if (selectedSuggestion < firstSuggestion)
			firstSuggestion = selectedSuggestion;
		else if (selectedSuggestion >= firstSuggestion + visibleSuggestions)
			firstSuggestion = selectedSuggestion - visibleSuggestions + 1;

		suggestionRows.clear();

		for (size_t index = firstSuggestion; index < std::min(firstSuggestion + visibleSuggestions, suggestions.size()); index++)
		{
			const auto& suggestion = suggestions[index];

			suggestionRows.push_back({ suggestion.name, suggestion.detail, suggestion.origin, static_cast<int>(index), index == selectedSuggestion });
		}

		State::Dirty("script_suggestions");
		State::Dirty("script_suggestion_position");
	}

	void CloseSuggestions()
	{
		if (suggestions.empty())
			return;

		suggestions.clear();
		RefreshSuggestions();
	}

	void ShowDocument()
	{
		auto* document = CurrentDocument();
		auto* editor = EditorElement();

		if (!document || !editor)
			return;

		editor->SetValue(document->text);
		pendingCursor = document->cursor;

		highlightedLines = LuaText::Highlight(document->text);
		linesChanged = true;

		nameDraft = LabelOf(document->name);
		deleteArmed = false;

		CloseSuggestions();

		State::Dirty("script_name");
		State::Dirty("script_delete_armed");
		State::Dirty("script_is_decryption");
		State::Dirty("script_in_use");

		RefreshFiles();
	}

	void SaveIfChanged()
	{
		auto* document = CurrentDocument();

		if (document && document->text != document->savedText)
			Save(*document);
	}

	void SelectScript(const std::string& name)
	{
		SaveIfChanged();

		if (!FindDocument(name))
		{
			const auto source = ReadFile(PathOf(name));

			if (!source)
			{
				State::ShowToast("Couldn't read " + State::DisplayPath(PathOf(name)));
				ScanFiles();
				RefreshFiles();
				return;
			}

			Document document{ .name = name };
			SetText(document, *source);

			std::error_code errorCode;
			document.fileTime = std::filesystem::last_write_time(PathOf(name), errorCode);

			documents.push_back(std::move(document));
		}

		selectedName = name;
		ScanFiles();
		ShowDocument();
	}

	std::string UnusedName(const std::string& wantedName)
	{
		const auto isUsed = [](const std::string& name) { return FindDocument(name) || std::filesystem::exists(PathOf(name)); };

		auto name = wantedName;

		for (int number = 2; isUsed(name); number++)
			name = std::format("{} {}", wantedName, number);

		return name;
	}

	void CreateScript(const std::string& wantedName, const std::string_view source)
	{
		SaveIfChanged();

		Document document{ .name = UnusedName(wantedName) };
		SetText(document, source);

		selectedName = document.name;
		documents.push_back(std::move(document));

		ShowDocument();
	}

	void OpenExample(const std::string& name)
	{
		const auto* file = UiFiles::Find(name + extension);
		if (!file)
			return;

		const auto* existing = FindDocument(name);

		if (existing || std::filesystem::exists(PathOf(name)))
			SelectScript(name);
		else
			CreateScript(name, file->contents);
	}

	void RenameScript()
	{
		auto* document = CurrentDocument();
		if (!document)
			return;

		auto name = Rml::StringUtilities::StripWhitespace(nameDraft);

		if (name.ends_with(extension))
			name.resize(name.size() - std::string_view(extension).size());

		if (name == LabelOf(document->name))
			return;

		const bool isValid = !name.empty() && !name.starts_with('.') && name.find_first_of(invalidNameCharacters) == std::string::npos;

		const auto previousName = document->name;

		name = previousName.substr(0, previousName.size() - LabelOf(previousName).size()) + name;

		if (!isValid || FindDocument(name) || std::filesystem::exists(PathOf(name)))
		{
			State::ShowToast(isValid ? LabelOf(name) + " already exists" : "Use a valid file name");
			nameDraft = LabelOf(previousName);
			State::Dirty("script_name");
			return;
		}

		const bool wasUsed = previousName == UsedDecryptionName();
		std::error_code errorCode;

		if (std::filesystem::exists(PathOf(document->name)))
			std::filesystem::rename(PathOf(document->name), PathOf(name), errorCode);

		if (errorCode)
		{
			State::ShowToast("Couldn't rename the script: " + errorCode.message());
			return;
		}

		document->name = name;
		selectedName = name;
		nameDraft = LabelOf(name);

		State::Dirty("script_name");

		if (wasUsed)
			handlers.useDecryption(PathOf(name));

		ScanFiles();
		RefreshFiles();
	}

	void OpenFirstScript()
	{
		for (const auto& name : ScriptNames())
		{
			if (IsDecryption(name) || IsHidden(name))
				continue;

			SelectScript(name);
			return;
		}

		CreateScript("Script", handlers.hasDump() ? worldScript : processScript);
	}

	void DeleteScript()
	{
		if (!deleteArmed)
		{
			deleteArmed = true;
			State::Dirty("script_delete_armed");
			return;
		}

		const auto name = selectedName;
		std::error_code errorCode;
		std::filesystem::remove(PathOf(name), errorCode);

		if (errorCode)
		{
			State::ShowToast("Couldn't delete the script: " + errorCode.message());
			return;
		}

		std::erase_if(documents, [&name](const Document& document) { return document.name == name; });
		selectedName.clear();

		ScanFiles();

		OpenFirstScript();
	}

	int LineAt(const std::string& text, const int cursor)
	{
		const auto end = text.begin() + std::min<ptrdiff_t>(Rml::StringUtilities::ConvertCharacterOffsetToByteOffset(text, cursor), static_cast<ptrdiff_t>(text.size()));

		return static_cast<int>(std::count(text.begin(), end, '\n'));
	}

	void Replace(Document& document, std::string text, const int selectionStart, const int selectionEnd)
	{
		auto* editor = EditorElement();
		if (!editor)
			return;

		editor->SetValue(text);
		editor->SetSelectionRange(selectionStart, selectionEnd);

		document.undo.push_back({ std::move(document.text), document.cursor });
		document.redo.clear();
		document.text = std::move(text);
		document.cursor = selectionEnd;
		document.lastEdit = {};
		document.errorLine = 0;

		highlightedLines = LuaText::Highlight(document.text);
		linesChanged = true;
	}

	void InsertText(Document& document, const std::string& inserted)
	{
		int selectionStart = 0;
		int selectionEnd = 0;
		EditorElement()->GetSelection(&selectionStart, &selectionEnd, nullptr);

		auto text = document.text;
		const auto first = static_cast<size_t>(Rml::StringUtilities::ConvertCharacterOffsetToByteOffset(text, selectionStart));
		const auto last = static_cast<size_t>(Rml::StringUtilities::ConvertCharacterOffsetToByteOffset(text, selectionEnd));

		text.replace(first, last - first, inserted);

		const int cursor = selectionStart + static_cast<int>(Rml::StringUtilities::LengthUTF8(inserted));
		Replace(document, std::move(text), cursor, cursor);
	}

	std::string IndentFor(const std::string& text, const size_t lineEnd)
	{
		const size_t previousBreak = lineEnd == 0 ? std::string::npos : text.rfind('\n', lineEnd - 1);
		const size_t lineStart = previousBreak == std::string::npos ? 0 : previousBreak + 1;
		const auto line = Rml::StringUtilities::StripWhitespace(text.substr(lineStart, lineEnd - lineStart));

		auto indent = text.substr(lineStart, std::min(text.find_first_not_of(' ', lineStart), lineEnd) - lineStart);

		const auto endsWithWord = [&line](const std::string_view word) { return line.ends_with(word) && (line.size() == word.size() || !std::isalnum(static_cast<unsigned char>(line[line.size() - word.size() - 1]))); };

		const bool opensFunction = line.contains("function") && line.ends_with(')') && !line.starts_with("--");
		const bool opensBlock = opensFunction || line.ends_with('{') || endsWithWord("then") || endsWithWord("do") || endsWithWord("else") || endsWithWord("repeat");

		if (opensBlock)
			indent += indentText;

		return indent;
	}

	template <typename Change>
	void ChangeLines(Document& document, const Change& change)
	{
		int selectionStart = 0;
		int selectionEnd = 0;
		EditorElement()->GetSelection(&selectionStart, &selectionEnd, nullptr);

		const int firstChanged = LineAt(document.text, selectionStart);
		const int lastChanged = LineAt(document.text, selectionEnd > selectionStart ? selectionEnd - 1 : selectionEnd);

		std::vector<std::string> changedLines;
		size_t position = 0;

		for (size_t lineStart = 0; lineStart <= document.text.size(); lineStart = position + 1)
		{
			position = std::min(document.text.find('\n', lineStart), document.text.size());
			changedLines.push_back(document.text.substr(lineStart, position - lineStart));
		}

		change(std::span(changedLines).subspan(static_cast<size_t>(firstChanged), static_cast<size_t>(lastChanged - firstChanged + 1)));

		std::string text;
		int rangeStart = 0;
		int rangeEnd = 0;

		for (size_t index = 0; index < changedLines.size(); index++)
		{
			if (index > 0)
				text += '\n';

			if (static_cast<int>(index) == firstChanged)
				rangeStart = static_cast<int>(Rml::StringUtilities::LengthUTF8(text));

			text += changedLines[index];

			if (static_cast<int>(index) == lastChanged)
				rangeEnd = static_cast<int>(Rml::StringUtilities::LengthUTF8(text));
		}

		if (text == document.text)
			return;

		const bool hasSelection = selectionEnd > selectionStart;
		const int lengthChange = static_cast<int>(Rml::StringUtilities::LengthUTF8(text)) - static_cast<int>(Rml::StringUtilities::LengthUTF8(document.text));
		const int cursor = std::max(rangeStart, selectionEnd + lengthChange);

		Replace(document, std::move(text), hasSelection ? rangeStart : cursor, hasSelection ? rangeEnd : cursor);
	}

	void Unindent(Document& document)
	{
		ChangeLines(document, [](const std::span<std::string> lines)
		{
			for (auto& line : lines)
				line.erase(0, std::min({ line.find_first_not_of(' '), line.size(), indentWidth }));
		});
	}

	void IndentLines(Document& document)
	{
		ChangeLines(document, [](const std::span<std::string> lines)
		{
			for (auto& line : lines)
			{
				if (!line.empty())
					line.insert(0, indentText);
			}
		});
	}

	void ToggleComment(Document& document)
	{
		ChangeLines(document, [](const std::span<std::string> lines)
		{
			const auto isBlank = [](const std::string& line) { return line.find_first_not_of(' ') == std::string::npos; };
			const auto isCommented = [&](const std::string& line) { return isBlank(line) || line.compare(line.find_first_not_of(' '), 2, "--") == 0; };

			const bool removes = std::ranges::all_of(lines, isCommented);

			for (auto& line : lines)
			{
				if (isBlank(line))
					continue;

				const size_t start = line.find_first_not_of(' ');

				if (removes)
					line.erase(start, line.compare(start, 3, "-- ") == 0 ? 3 : 2);
				else
					line.insert(start, "-- ");
			}
		});
	}

	bool IsNameCharacter(const char character)
	{
		return std::isalnum(static_cast<unsigned char>(character)) || character == '_';
	}

	char Folded(const char character)
	{
		return static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
	}

	bool StartsWithFolded(const std::string_view text, const std::string_view prefix)
	{
		return text.size() >= prefix.size() && std::ranges::equal(text.substr(0, prefix.size()), prefix, {}, &Folded, &Folded);
	}

	bool ContainsFolded(const std::string_view text, const std::string_view part)
	{
		return part.empty() || !std::ranges::search(text, part, {}, &Folded, &Folded).empty();
	}

	std::string ArgumentsOf(const std::string_view name)
	{
		if (const auto found = functionArguments.find(name); found != functionArguments.end())
			return std::string(found->second);

		if (name.starts_with("Process.Read"))
			return "(address)";

		if (name.starts_with("Process.Write"))
			return "(address, value)";

		if (name.starts_with("Bits.Ro"))
			return "(value, count)";

		return name.starts_with("Bits.Bswap") ? "(value)" : "(...)";
	}

	const std::vector<ScriptWindow::Suggestion>& LibraryFunctions()
	{
		if (libraryFunctions)
			return *libraryFunctions;

		libraryFunctions.emplace();

		std::istringstream lines(handlers.createEngine()->Run(listFunctionsScript).output);

		for (std::string line; std::getline(lines, line);)
		{
			const size_t separator = line.rfind(' ');
			auto name = line.substr(0, separator);
			const auto kind = line.substr(separator + 1);

			const bool isName = std::ranges::all_of(name, [](const char character) { return IsNameCharacter(character) || character == '.'; });
			const bool isInternal = name.starts_with("sol") || name.starts_with("Game") || name.starts_with('_') || name.contains("._");

			if (!isName || isInternal)
				continue;

			auto arguments = kind == "function" ? ArgumentsOf(name) : std::string();

			libraryFunctions->push_back({ std::move(name), arguments.empty() ? (kind == "table" ? "library" : kind) : arguments, "", arguments });
		}

		std::ranges::sort(*libraryFunctions, {}, &ScriptWindow::Suggestion::name);

		return *libraryFunctions;
	}

	void AddLibrarySuggestions(std::vector<ScriptWindow::Suggestion>& entries, const std::string& text, const size_t start, const bool isDecryption)
	{
		std::string table;

		if (start > 0 && text[start - 1] == '.')
		{
			size_t tableStart = start - 1;

			while (tableStart > 0 && IsNameCharacter(text[tableStart - 1]))
				tableStart--;

			if (tableStart > 0 && (text[tableStart - 1] == '.' || text[tableStart - 1] == ':'))
				return;

			table = text.substr(tableStart, start - tableStart);
		}

		for (const auto& function : LibraryFunctions())
		{
			const bool isMember = function.name.contains('.');
			const bool isGameFunction = function.name == "GetWorld" || function.name == "FindObject" || function.name == "Sleep";

			if (isMember != !table.empty() || !function.name.starts_with(table) || (isDecryption && isGameFunction))
				continue;

			auto entry = function;
			entry.name.erase(0, table.size());
			entries.push_back(std::move(entry));
		}

		if (!table.empty())
			return;

		for (const char* keyword : { "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "if", "in", "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while" })
			entries.push_back({ keyword, "keyword" });

		if (isDecryption)
		{
			for (const char* hookTable : { "Decrypt", "Find", "Exec" })
				entries.push_back({ hookTable, "hooks" });
		}
	}

	void PlaceSuggestions(const Document& document)
	{
		auto* editor = EditorElement();
		const float scale = Interface::GetContext()->GetDensityIndependentPixelRatio();

		const size_t lineStart = suggestionStart == 0 ? 0 : document.text.rfind('\n', suggestionStart - 1) + 1;
		const auto line = std::count(document.text.begin(), document.text.begin() + static_cast<ptrdiff_t>(suggestionStart), '\n');
		const auto textBefore = document.text.substr(lineStart, suggestionStart - lineStart);

		const float lineTop = (editorPadding + static_cast<float>(line) * lineHeight) * scale - editor->GetScrollTop();
		const float textLeft = editorSidePadding * scale + static_cast<float>(Rml::ElementUtilities::GetStringWidth(editor, textBefore)) - editor->GetScrollLeft();

		const float height = (static_cast<float>(suggestionRows.size() + 1) * suggestionHeight + 10.0f) * scale;
		const float below = lineTop + lineHeight * scale;
		const bool fitsBelow = below + height <= editor->GetClientHeight() || lineTop < height;

		suggestionsTop = std::format("{}px", fitsBelow ? below : lineTop - height);
		suggestionsLeft = std::format("{}px", std::max(0.0f, std::min(textLeft, editor->GetClientWidth() - suggestionsWidth * scale)));

		State::Dirty("script_suggestions_top");
		State::Dirty("script_suggestions_left");
	}

	void FindSuggestions(const bool isRequested)
	{
		constexpr size_t minimumTypedLength = 2;

		const auto* document = CurrentDocument();
		if (!document)
			return;

		const auto cursor = static_cast<size_t>(Rml::StringUtilities::ConvertCharacterOffsetToByteOffset(document->text, document->cursor));
		const bool isDecryption = IsDecryption(document->name);

		auto found = handlers.suggest(document->text, cursor, isDecryption);

		const auto typed = std::string_view(document->text).substr(found.start, cursor - found.start);
		const char previous = found.start > 0 ? document->text[found.start - 1] : ' ';
		const bool isMember = previous == '.' || previous == ':';
		const bool isInString = previous == '"' || previous == '\'';
		const bool canUseLibrary = found.canUseLibrary && !isInString && previous != ':';

		if (canUseLibrary && (!isMember || found.entries.empty()))
			AddLibrarySuggestions(found.entries, document->text, found.start, isDecryption);

		const bool isTooShort = !isMember && !isInString && !isRequested && typed.size() < minimumTypedLength;

		if (isTooShort)
			found.entries.clear();

		std::erase_if(found.entries, [&](const ScriptWindow::Suggestion& entry) { return isMember || isInString ? !ContainsFolded(entry.name, typed) : !StartsWithFolded(entry.name, typed); });

		std::ranges::stable_sort(found.entries, {}, [&](const ScriptWindow::Suggestion& entry) { return entry.name == typed ? 0 : entry.name.starts_with(typed) ? 1 : StartsWithFolded(entry.name, typed) ? 2 : 3; });

		if (found.entries.size() > maximumSuggestions)
			found.entries.resize(maximumSuggestions);

		const bool isComplete = !found.entries.empty() && found.entries.front().name == typed;

		if (found.entries.empty() || (isComplete && !isRequested))
		{
			CloseSuggestions();
			return;
		}

		suggestions = std::move(found.entries);
		suggestionStart = found.start;
		selectedSuggestion = 0;
		firstSuggestion = 0;

		RefreshSuggestions();
		PlaceSuggestions(*document);
	}

	void MoveSuggestion(const int rows)
	{
		const auto count = static_cast<ptrdiff_t>(suggestions.size());

		selectedSuggestion = static_cast<size_t>((static_cast<ptrdiff_t>(selectedSuggestion) + rows + count) % count);
		RefreshSuggestions();
	}

	void AcceptSuggestion(const size_t index)
	{
		auto* document = CurrentDocument();
		auto* editor = EditorElement();

		if (!document || !editor || index >= suggestions.size())
			return;

		const auto suggestion = suggestions[index];
		const size_t start = suggestionStart;
		const auto cursor = static_cast<size_t>(Rml::StringUtilities::ConvertCharacterOffsetToByteOffset(document->text, document->cursor));

		CloseSuggestions();
		editor->Focus();

		const bool isFollowedByCall = cursor < document->text.size() && document->text[cursor] == '(';
		const bool addsCall = !suggestion.arguments.empty() && !isFollowedByCall;
		const bool takesArguments = addsCall && suggestion.arguments != "()";

		auto text = document->text;
		text.replace(start, cursor - start, suggestion.name + (addsCall ? "()" : ""));

		const auto newCursor = start + suggestion.name.size() + (addsCall ? (takesArguments ? 1 : 2) : 0);
		const int position = Rml::StringUtilities::ConvertByteOffsetToCharacterOffset(text, static_cast<int>(newCursor));

		Replace(*document, std::move(text), position, position);
		skipsClosingParenthesis = takesArguments;

		RefreshFiles();
	}

	bool HandleSuggestionKey(const Rml::Input::KeyIdentifier key)
	{
		if (suggestions.empty())
			return false;

		switch (key)
		{
		case Rml::Input::KI_UP: MoveSuggestion(-1); return true;
		case Rml::Input::KI_DOWN: MoveSuggestion(1); return true;
		case Rml::Input::KI_ESCAPE: CloseSuggestions(); return true;
		case Rml::Input::KI_TAB: AcceptSuggestion(selectedSuggestion); return true;

		case Rml::Input::KI_RETURN:
		case Rml::Input::KI_NUMPADENTER:
			ignoresNewline = true;
			AcceptSuggestion(selectedSuggestion);
			return true;

		default: return false;
		}
	}

	void ReadEditor()
	{
		auto* document = CurrentDocument();
		auto* editor = EditorElement();

		if (!document || !editor)
			return;

		int cursor = 0;
		editor->GetSelection(nullptr, &cursor, nullptr);

		auto text = editor->GetValue();

		if (text == document->text)
		{
			const bool movedCursor = IsEditorFocused() && document->cursor != cursor;

			if (movedCursor)
			{
				document->cursor = cursor;
				CloseSuggestions();
			}

			return;
		}

		const auto now = Clock::now();
		const bool joinsLastEdit = now - document->lastEdit < historyInterval && !document->undo.empty();

		const auto cursorByte = static_cast<size_t>(Rml::StringUtilities::ConvertCharacterOffsetToByteOffset(text, cursor));
		const bool addedLine = text.size() == document->text.size() + 1 && cursorByte > 0 && text[cursorByte - 1] == '\n';

		if (std::exchange(ignoresNewline, false) && addedLine)
		{
			editor->SetValue(document->text);
			editor->SetSelectionRange(document->cursor, document->cursor);
			return;
		}

		if (addedLine)
		{
			const auto indent = IndentFor(text, cursorByte - 1);

			if (!indent.empty())
			{
				text.insert(cursorByte, indent);
				cursor += static_cast<int>(indent.size());

				editor->SetValue(text);
				editor->SetSelectionRange(cursor, cursor);
			}
		}

		const bool typedClosing = text.size() == document->text.size() + 1 && cursorByte > 0 && cursorByte < text.size() && text[cursorByte - 1] == ')' && text[cursorByte] == ')';

		if (skipsClosingParenthesis && typedClosing)
		{
			text.erase(cursorByte, 1);

			editor->SetValue(text);
			editor->SetSelectionRange(cursor, cursor);
		}

		if (typedClosing || addedLine)
			skipsClosingParenthesis = false;

		if (!joinsLastEdit)
			document->undo.push_back({ document->text, document->cursor });

		if (document->undo.size() > maximumHistory)
			document->undo.erase(document->undo.begin());

		document->redo.clear();

		const bool hasTyped = text.size() > document->text.size() && !addedLine;
		const bool updatesSuggestions = hasTyped || (!suggestions.empty() && !addedLine);

		document->text = std::move(text);
		document->cursor = cursor;
		document->lastEdit = now;
		document->errorLine = 0;

		highlightedLines = LuaText::Highlight(document->text);
		linesChanged = true;

		if (updatesSuggestions)
			FindSuggestions(false);
		else
			CloseSuggestions();

		RefreshFiles();
	}

	void StepHistory(Document& document, std::vector<Snapshot>& from, std::vector<Snapshot>& to)
	{
		if (from.empty())
			return;

		to.push_back({ std::move(document.text), document.cursor });

		auto snapshot = std::move(from.back());
		from.pop_back();

		document.text = std::move(snapshot.text);
		document.cursor = snapshot.cursor;
		document.lastEdit = {};

		ShowDocument();
	}

	void JumpToLine(const int line)
	{
		const auto* document = CurrentDocument();
		if (!document || line <= 0)
			return;

		size_t position = 0;

		for (int current = 1; current < line; current++)
		{
			const size_t next = document->text.find('\n', position);
			if (next == std::string::npos)
				break;

			position = next + 1;
		}

		pendingCursor = Rml::StringUtilities::ConvertByteOffsetToCharacterOffset(document->text, static_cast<int>(position));
	}

	int ErrorLine(const std::string_view text, const std::string& name)
	{
		const auto prefix = IsDecryption(name) ? LabelOf(name) + extension + ":" : name + ":";
		const size_t found = text.find(prefix);
		if (found == std::string_view::npos)
			return 0;

		int line = 0;
		std::from_chars(text.data() + found + prefix.size(), text.data() + text.size(), line);

		return line;
	}

	void AddOutput(const std::string& text, const bool isError)
	{
		size_t position = 0;

		while (position <= text.size())
		{
			const size_t lineEnd = std::min(text.find('\n', position), text.size());

			if (lineEnd > position || lineEnd < text.size())
				output.push_back({ WithSpaces(std::string_view(text).substr(position, lineEnd - position)), isError });

			position = lineEnd + 1;
		}

		if (output.size() > maximumOutputLines)
			output.erase(output.begin(), output.end() - maximumOutputLines);

		outputChanged = true;
	}

	void SetStatus(Rml::String text)
	{
		if (text == statusText)
			return;

		statusText = std::move(text);
		State::Dirty("script_status");
	}

	void ReceiveOutput(ScriptRun& run, const std::string& text)
	{
		const std::scoped_lock lock(run.mutex);

		run.pendingLines.push_back(text);

		if (run.pendingLines.size() > maximumOutputLines)
		{
			run.pendingLines.pop_front();
			run.droppedLines++;
		}
	}

	ScriptWindow::Task ScriptTask(ScriptRun& run, const std::string& source)
	{
		const std::shared_ptr<ScriptEngine> engine = handlers.createEngine();

		engine->RemoveTimeLimit();
		engine->SetOutputHandler([&run](const std::string& text) { ReceiveOutput(run, text); });

		return {
			.run = [engine, source, name = run.name] { return engine->Run(source, "@" + name); },
			.stop = [engine] { engine->RequestStop(); },
		};
	}

	void RunScript()
	{
		auto* document = CurrentDocument();

		if (!document || scriptRun)
			return;

		if (!State::process)
		{
			State::ShowToast("Attach to a game first");
			return;
		}

		if (!Save(*document))
			return;

		ScanFiles();
		RefreshFiles();

		output.clear();
		outputChanged = true;

		document->errorLine = 0;
		linesChanged = true;
		stopping = false;

		scriptRun = std::make_unique<ScriptRun>();
		scriptRun->name = document->name;
		scriptRun->startTime = Clock::now();
		scriptRun->task = IsDecryption(document->name) ? handlers.testDecryption(PathOf(document->name)) : ScriptTask(*scriptRun, document->text);

		scriptRun->worker = std::jthread([run = scriptRun.get()]
		{
			auto result = run->task.run();

			{
				const std::scoped_lock lock(run->mutex);
				run->result = std::move(result);
			}

			Window::Wake();
		});

		State::Dirty("script_running");
		State::Dirty("script_stopping");
	}

	void StopScript()
	{
		if (!scriptRun)
			return;

		stopping = true;
		scriptRun->task.stop();

		State::Dirty("script_stopping");
	}

	void FinishRun(const ScriptResult& result)
	{
		const auto seconds = std::chrono::duration<double>(Clock::now() - scriptRun->startTime).count();
		const auto name = scriptRun->name;

		scriptRun->worker.join();
		scriptRun.reset();
		stopping = false;

		if (!result.output.empty())
			AddOutput(result.output, false);

		if (!result.returnValue.empty())
			AddOutput("Returned: " + result.returnValue, false);

		if (!result.succeeded && !result.stopped)
		{
			AddOutput(result.error, true);

			if (auto* document = FindDocument(name))
				document->errorLine = ErrorLine(result.error, name);

			linesChanged = true;
		}

		SetStatus(std::format("{} {} {:.2f} s", LabelOf(name), result.stopped ? "stopped after" : result.succeeded ? "finished in" : "failed after", seconds));

		State::Dirty("script_running");
		State::Dirty("script_stopping");
	}

	void UpdateRun()
	{
		if (!scriptRun)
			return;

		std::deque<std::string> lines;
		std::optional<ScriptResult> result;
		size_t droppedLines = 0;

		{
			const std::scoped_lock lock(scriptRun->mutex);

			lines.swap(scriptRun->pendingLines);
			result = std::move(scriptRun->result);
			droppedLines = std::exchange(scriptRun->droppedLines, 0);
		}

		if (droppedLines > 0)
			AddOutput(std::format("... {} lines were printed too fast to show", droppedLines), true);

		for (const auto& line : lines)
			AddOutput(line, false);

		if (result)
		{
			FinishRun(*result);
			return;
		}

		const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - scriptRun->startTime).count();
		const auto activity = scriptRun->task.activity ? scriptRun->task.activity() : std::string();
		const auto text = activity.empty() ? LabelOf(scriptRun->name) + " is running" : activity;

		SetStatus(std::format("{}, {}:{:02}", text, seconds / 60, seconds % 60));
	}

	void UseDecryption()
	{
		auto* document = CurrentDocument();

		if (!document || !IsDecryption(document->name) || !Save(*document))
			return;

		if (handlers.useDecryption(PathOf(document->name)))
			State::ShowToast("The next dump uses this script");

		ScanFiles();
		RefreshFiles();
	}

	void ExportScript()
	{
		const auto* document = CurrentDocument();

		if (!document || !handlers.hasDump())
			return;

		const auto written = handlers.exportScript(document->text, document->name);

		output.clear();
		AddOutput(written ? *written : "This script can't be exported to C++:\n" + written.error(), !written);
	}

	void CheckFiles()
	{
		const auto now = Clock::now();
		if (now < nextFileCheck)
			return;

		nextFileCheck = now + fileCheckInterval;

		ScanFiles();

		auto* document = CurrentDocument();

		if (document && document->text == document->savedText)
		{
			std::error_code errorCode;
			const auto path = PathOf(document->name);
			const auto fileTime = std::filesystem::last_write_time(path, errorCode);

			if (!errorCode && fileTime != document->fileTime)
			{
				document->fileTime = fileTime;

				const auto source = ReadFile(path);

				if (source && WithSpaces(*source) != document->text)
				{
					document->undo.push_back({ document->text, document->cursor });
					SetText(*document, *source);
					ShowDocument();
				}
			}
		}

		RefreshFiles();
	}

	void UpdateLines()
	{
		const auto* document = CurrentDocument();
		auto* editor = EditorElement();

		if (!document || !editor || editor->GetClientHeight() <= 0.0f)
			return;

		const float linePixels = lineHeight * Interface::GetContext()->GetDensityIndependentPixelRatio();
		const float scrollTop = editor->GetScrollTop();
		const auto newFirst = static_cast<size_t>(std::max(0.0f, std::floor(scrollTop / linePixels)));
		const auto newVisible = static_cast<size_t>(std::ceil(editor->GetClientHeight() / linePixels)) + 1;

		auto newTop = std::format("{}px", static_cast<float>(newFirst) * linePixels - scrollTop);
		auto newLeft = std::format("{}px", -editor->GetScrollLeft());

		if (newTop != linesTop)
		{
			linesTop = std::move(newTop);
			State::Dirty("script_lines_top");
		}

		if (newLeft != linesLeft)
		{
			linesLeft = std::move(newLeft);
			State::Dirty("script_lines_left");
		}

		if (!linesChanged && newFirst == firstLine && newVisible == visibleLines)
			return;

		linesChanged = false;
		firstLine = newFirst;
		visibleLines = newVisible;

		lineRows.clear();

		for (size_t index = firstLine; index < std::min(firstLine + visibleLines, highlightedLines.size()); index++)
		{
			const int number = static_cast<int>(index) + 1;

			lineRows.push_back({ number, highlightedLines[index], number == document->errorLine });
		}

		State::Dirty("script_lines");
	}

	void UpdateOutput()
	{
		if (outputChanged)
		{
			outputList.ScrollToEnd();
			State::Dirty("script_output_count");
		}

		const bool moved = outputList.Update(output.size());

		if (!moved && !outputChanged)
			return;

		outputChanged = false;

		outputRows.assign(output.begin() + static_cast<ptrdiff_t>(outputList.First()), output.begin() + static_cast<ptrdiff_t>(outputList.Last()));
		State::Dirty("script_output");
	}

	void OpenScreen()
	{
		if (State::screen != "scripts")
			previousScreen = State::screen;

		State::SetScreen("scripts");

		ScanFiles();

		if (CurrentDocument())
			ShowDocument();
		else
			OpenFirstScript();
	}

	void CopyOutput()
	{
		std::string text;

		for (const auto& row : output)
			text += row.text + "\n";

		State::CopyText(text, "Copied the output");
	}

	void ScriptAction(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
	{
		const auto action = WindowHelpers::ArgumentString(arguments, 0);

		if (action != "delete" && deleteArmed)
		{
			deleteArmed = false;
			State::Dirty("script_delete_armed");
		}

		if (action == "open_screen")
			OpenScreen();
		else if (action == "close_screen")
		{
			SaveIfChanged();
			State::SetScreen(previousScreen);
		}
		else if (action == "select")
			SelectScript(WindowHelpers::ArgumentString(arguments, 1));
		else if (action == "example")
			OpenExample(WindowHelpers::ArgumentString(arguments, 1));
		else if (action == "new")
			CreateScript("Script", handlers.hasDump() ? worldScript : processScript);
		else if (action == "new_decryption")
			CreateScript(std::string(decryptionPrefix) + "Decryption", decryptionScript);
		else if (action == "use")
			UseDecryption();
		else if (action == "toggle_hidden")
		{
			showsHidden = !showsHidden;
			State::Dirty("script_shows_hidden");
			RefreshFiles();
		}
		else if (action == "rename")
			RenameScript();
		else if (action == "delete")
			DeleteScript();
		else if (action == "run")
			RunScript();
		else if (action == "stop")
			StopScript();
		else if (action == "export")
			ExportScript();
		else if (action == "clear")
		{
			output.clear();
			outputChanged = true;
		}
		else if (action == "copy")
			CopyOutput();
		else if (action == "accept_suggestion")
			AcceptSuggestion(static_cast<size_t>(WindowHelpers::ArgumentInt(arguments, 1)));
		else if (action == "jump")
			JumpToLine(ErrorLine(WindowHelpers::ArgumentString(arguments, 1), selectedName));
	}

	bool HandleEditorKey(Document& document, const Rml::Input::KeyIdentifier key, const bool controlDown, const bool shiftDown)
	{
		if (key == Rml::Input::KI_TAB && !controlDown)
		{
			Rml::String selectedText;
			EditorElement()->GetSelection(nullptr, nullptr, &selectedText);

			if (shiftDown)
				Unindent(document);
			else if (selectedText.contains('\n'))
				IndentLines(document);
			else
				InsertText(document, indentText);

			return true;
		}

		if (!controlDown)
			return false;

		switch (key)
		{
		case Rml::Input::KI_SPACE: FindSuggestions(true); return true;
		case Rml::Input::KI_Z: StepHistory(document, shiftDown ? document.redo : document.undo, shiftDown ? document.undo : document.redo); return true;
		case Rml::Input::KI_Y: StepHistory(document, document.redo, document.undo); return true;
		case Rml::Input::KI_OEM_2: ToggleComment(document); return true;

		case Rml::Input::KI_V:
		{
			Rml::String clipboardText;
			Rml::GetSystemInterface()->GetClipboardText(clipboardText);

			InsertText(document, WithSpaces(clipboardText));
			return true;
		}

		default: return false;
		}
	}
}

void ScriptWindow::SetHandlers(Handlers newHandlers)
{
	handlers = std::move(newHandlers);
}

void ScriptWindow::Bind(Rml::DataModelConstructor& constructor)
{
	if (auto tokenHandle = constructor.RegisterStruct<LuaText::Token>())
	{
		tokenHandle.RegisterMember("text", &LuaText::Token::text);
		tokenHandle.RegisterMember("style", &LuaText::Token::style);
	}

	constructor.RegisterArray<std::vector<LuaText::Token>>();

	if (auto lineHandle = constructor.RegisterStruct<LineRow>())
	{
		lineHandle.RegisterMember("number", &LineRow::number);
		lineHandle.RegisterMember("tokens", &LineRow::tokens);
		lineHandle.RegisterMember("error", &LineRow::hasError);
	}

	constructor.RegisterArray<std::vector<LineRow>>();

	if (auto fileHandle = constructor.RegisterStruct<FileRow>())
	{
		fileHandle.RegisterMember("name", &FileRow::name);
		fileHandle.RegisterMember("label", &FileRow::label);
		fileHandle.RegisterMember("group", &FileRow::group);
		fileHandle.RegisterMember("note", &FileRow::note);
		fileHandle.RegisterMember("selected", &FileRow::isSelected);
	}

	constructor.RegisterArray<std::vector<FileRow>>();

	if (auto outputHandle = constructor.RegisterStruct<OutputRow>())
	{
		outputHandle.RegisterMember("text", &OutputRow::text);
		outputHandle.RegisterMember("error", &OutputRow::isError);
	}

	constructor.RegisterArray<std::vector<OutputRow>>();

	if (auto suggestionHandle = constructor.RegisterStruct<SuggestionRow>())
	{
		suggestionHandle.RegisterMember("name", &SuggestionRow::name);
		suggestionHandle.RegisterMember("detail", &SuggestionRow::detail);
		suggestionHandle.RegisterMember("origin", &SuggestionRow::origin);
		suggestionHandle.RegisterMember("index", &SuggestionRow::index);
		suggestionHandle.RegisterMember("selected", &SuggestionRow::isSelected);
	}

	constructor.RegisterArray<std::vector<SuggestionRow>>();

	constructor.Bind("script_suggestions", &suggestionRows);
	constructor.Bind("script_suggestions_top", &suggestionsTop);
	constructor.Bind("script_suggestions_left", &suggestionsLeft);
	constructor.BindFunc("script_suggestion_position", [](Rml::Variant& value) { value = std::format("{} of {}", selectedSuggestion + 1, suggestions.size()); });

	constructor.Bind("script_files", &fileRows);
	constructor.Bind("script_lines", &lineRows);
	constructor.Bind("script_lines_top", &linesTop);
	constructor.Bind("script_lines_left", &linesLeft);
	constructor.Bind("script_output", &outputRows);
	constructor.Bind("script_name", &nameDraft);
	constructor.Bind("script_status", &statusText);
	constructor.Bind("script_delete_armed", &deleteArmed);
	constructor.Bind("script_stopping", &stopping);
	constructor.Bind("script_hidden", &hiddenScripts);
	constructor.Bind("script_shows_hidden", &showsHidden);

	outputList.Bind(constructor, "script_output_top", "script_output_bottom");

	constructor.BindFunc("script_output_count", [](Rml::Variant& value) { value = static_cast<int>(output.size()); });
	constructor.BindFunc("script_is_decryption", [](Rml::Variant& value) { value = IsDecryption(selectedName); });
	constructor.BindFunc("script_in_use", [](Rml::Variant& value) { value = handlers.usedDecryption && IsDecryption(selectedName) && selectedName == UsedDecryptionName(); });
	constructor.BindFunc("script_running", [](Rml::Variant& value) { value = IsRunning(); });
	constructor.BindFunc("script_can_export", [](Rml::Variant& value) { value = handlers.hasDump && handlers.hasDump(); });

	constructor.BindEventCallback("script", &ScriptAction);
}

void ScriptWindow::Update()
{
	UpdateRun();

	if (State::screen != "scripts")
		return;

	ReadEditor();
	CheckFiles();

	if (!suggestions.empty() && !IsEditorFocused() && !AreSuggestionsFocused())
		CloseSuggestions();

	auto* editor = EditorElement();

	if (pendingCursor && editor && editor->IsVisible(true) && editor->GetClientHeight() > 0.0f)
	{
		editor->Focus();
		editor->SetSelectionRange(*pendingCursor, *pendingCursor);
		pendingCursor.reset();
	}

	UpdateLines();
	UpdateOutput();
}

void ScriptWindow::OpenDecryption(const std::filesystem::path& path)
{
	const auto name = DecryptionName(path);

	if (!FindDocument(name) && !std::filesystem::exists(path))
	{
		State::ShowToast("Couldn't find " + State::DisplayPath(path));
		return;
	}

	OpenScreen();
	SelectScript(name);
}

bool ScriptWindow::HandleKey(Rml::Event& event)
{
	if (State::screen != "scripts" || !State::dialog.empty())
		return false;

	const auto key = static_cast<Rml::Input::KeyIdentifier>(event.GetParameter<int>("key_identifier", 0));
	const bool controlDown = event.GetParameter<int>("ctrl_key", 0) != 0;
	const bool shiftDown = event.GetParameter<int>("shift_key", 0) != 0;
	const bool isEnter = key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER;

	ReadEditor();

	if (key == Rml::Input::KI_F5 && shiftDown)
	{
		StopScript();
		return true;
	}

	if (key == Rml::Input::KI_F5 || (controlDown && isEnter))
	{
		ignoresNewline = isEnter && IsEditorFocused();
		CloseSuggestions();
		RunScript();
		return true;
	}

	auto* document = CurrentDocument();

	if (controlDown && key == Rml::Input::KI_S && document)
	{
		if (Save(*document))
			State::ShowToast("Saved " + State::DisplayPath(PathOf(document->name)));

		ScanFiles();
		RefreshFiles();
		return true;
	}

	if (document && IsEditorFocused() && !controlDown && !shiftDown && HandleSuggestionKey(key))
		return true;

	return document && IsEditorFocused() && HandleEditorKey(*document, key, controlDown, shiftDown);
}

bool ScriptWindow::IsRunning()
{
	return scriptRun != nullptr;
}

void ScriptWindow::Shutdown()
{
	StopScript();

	if (scriptRun)
	{
		scriptRun->worker.join();
		scriptRun.reset();
	}

	for (auto& document : documents)
	{
		if (document.text != document.savedText)
			Save(document);
	}
}
