#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shobjidl.h>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cwchar>
#include <thread>
#include <vector>
#include "Settings.h"
#include "resource.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")

namespace {
constexpr wchar_t Section[] = L"Settings";

int Clamp(int value, Range range)
{
	return std::clamp(value, range.Min, range.Max);
}

std::wstring JoinPath(const std::wstring &dir, const std::wstring &name)
{
	if (dir.empty())
		return name;
	if (dir.back() == L'\\' || dir.back() == L'/')
		return dir + name;
	return dir + L"\\" + name;
}

// Converts an existing non-UTF-16LE INI file (e.g., UTF-8 or ANSI) in place to
// UTF-16LE with BOM so Win32 *PrivateProfile* APIs preserve non-ASCII paths.
void EnsureUtf16Ini(const std::wstring &path, bool onlyIfNonAscii)
{
	HANDLE in = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (in == INVALID_HANDLE_VALUE)
		return;
	LARGE_INTEGER fileSize{};
	const bool gotSize = GetFileSizeEx(in, &fileSize) != FALSE;
	if (!gotSize || fileSize.QuadPart <= 0 || fileSize.QuadPart > 4 * 1024 * 1024) {
		CloseHandle(in);
		return;
	}
	std::vector<BYTE> raw(static_cast<size_t>(fileSize.QuadPart));
	DWORD read = 0;
	const bool readOk = ReadFile(in, raw.data(), static_cast<DWORD>(raw.size()), &read, nullptr)
		&& read == raw.size();
	CloseHandle(in);
	if (!readOk)
		return;
	// Already UTF-16LE with BOM.
	if (raw.size() >= 2 && raw[0] == 0xFF && raw[1] == 0xFE)
		return;
	// On Load(), leave pure-ASCII existing files untouched (preserves hash/mtime).
	if (onlyIfNonAscii && std::all_of(raw.begin(), raw.end(), [](BYTE b) { return b < 0x80; }))
		return;

	std::wstring wide;
	if (raw.size() >= 2 && raw[0] == 0xFE && raw[1] == 0xFF) {
		// UTF-16BE with BOM -> swap bytes.
		const size_t chars = (raw.size() - 2) / 2;
		wide.resize(chars);
		for (size_t i = 0; i < chars; ++i)
			wide[i] = static_cast<wchar_t>((raw[2 + i * 2] << 8) | raw[2 + i * 2 + 1]);
	} else if (std::find(raw.begin(), raw.end(), BYTE(0)) != raw.end()) {
		return; // UTF-16 without a BOM, or not text at all
	} else {
		size_t offset = 0;
		bool utf8Bom = false;
		if (raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
			offset = 3;
			utf8Bom = true;
		}
		const char *src = reinterpret_cast<const char *>(raw.data() + offset);
		const int srcLen = static_cast<int>(raw.size() - offset);
		if (srcLen > 0) {
			int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, srcLen, nullptr, 0);
			UINT codePage = CP_UTF8;
			DWORD flags = MB_ERR_INVALID_CHARS;
			if (needed <= 0 && !utf8Bom) {
				codePage = CP_ACP;
				flags = 0;
				needed = MultiByteToWideChar(codePage, flags, src, srcLen, nullptr, 0);
			}
			if (needed <= 0)
				return;
			wide.resize(static_cast<size_t>(needed));
			if (MultiByteToWideChar(codePage, flags, src, srcLen, wide.data(), needed) != needed)
				return;
		}
	}

	// Write a new file and then replace the ini with it, so that a failure (a full
	// disk, a read-only ini or folder) leaves the settings as they were.
	wide.insert(wide.begin(), L'\uFEFF');
	const auto temporary = path + L".tmp";
	HANDLE out = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0,
		nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (out == INVALID_HANDLE_VALUE)
		return;
	const DWORD size = static_cast<DWORD>(wide.size() * sizeof(wchar_t));
	DWORD written = 0;
	const bool ok = WriteFile(out, wide.data(), size, &written, nullptr) && written == size
		&& FlushFileBuffers(out);
	CloseHandle(out);
	if (!ok || !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		DeleteFileW(temporary.c_str());
}

std::wstring GetText(HWND dialog, int id)
{
	HWND control = GetDlgItem(dialog, id);
	std::wstring text(GetWindowTextLengthW(control) + 1, L'\0');
	text.resize(GetWindowTextW(control, &text[0], static_cast<int>(text.size())));
	const auto first = text.find_first_not_of(L" \t");
	const auto last = text.find_last_not_of(L" \t");
	return first == std::wstring::npos ? std::wstring() : text.substr(first, last - first + 1);
}

// Shows why a value is refused, without a modal message box.
void Refuse(HWND dialog, int id, const wchar_t *message)
{
	HWND control = GetDlgItem(dialog, id);
	HWND edit = control;
	wchar_t name[16];
	if (GetClassNameW(control, name, 16) && !_wcsicmp(name, L"ComboBox"))
		edit = FindWindowExW(control, nullptr, L"Edit", nullptr); // The combo box's own edit
	SetFocus(edit ? edit : control);
	if (edit) {
		SendMessageW(edit, EM_SETSEL, 0, -1);
		EDITBALLOONTIP tip{sizeof(tip), L"WhisperCaption", message, TTI_WARNING};
		SendMessageW(edit, EM_SHOWBALLOONTIP, 0, reinterpret_cast<LPARAM>(&tip));
	}
}

// Reads a whole number in the range, or fails. Empty is allowed when empty
// is given, and then returns that value.
bool ReadNumber(HWND dialog, int id, Range range, int &value, const int *empty = nullptr)
{
	const auto text = GetText(dialog, id);
	if (text.empty() && empty) {
		value = *empty;
		return true;
	}
	if (!text.empty() && text.size() <= 6 && std::all_of(text.begin(), text.end(),
			[](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
		value = _wtoi(text.c_str());
		if (value >= range.Min && value <= range.Max)
			return true;
	}
	wchar_t message[64];
	swprintf_s(message, L"%d～%d の数値を入力してください。", range.Min, range.Max);
	Refuse(dialog, id, message);
	return false;
}

std::wstring ModelDirectory(HWND dialog, const SettingsDialog &self)
{
	const auto directory = GetText(dialog, IDC_DIRECTORY);
	return directory.empty() ? self.DefaultDirectory : directory;
}

// Lists the models of the folder, keeping the text being edited: whisper.cpp's
// *.bin and Parakeet's parakeet*.gguf, but not the other GGUF files there, such
// as the VAD model and TranslateGemma.
void ListModels(HWND dialog, const SettingsDialog &self)
{
	HWND combo = GetDlgItem(dialog, IDC_MODEL);
	const auto text = GetText(dialog, IDC_MODEL);
	SendMessageW(combo, CB_RESETCONTENT, 0, 0);
	for (auto pattern : {L"*.bin", L"parakeet*.gguf"}) {
		WIN32_FIND_DATAW found;
		HANDLE find = FindFirstFileW(JoinPath(ModelDirectory(dialog, self), pattern).c_str(), &found);
		if (find == INVALID_HANDLE_VALUE)
			continue;
		do {
			if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
				SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(found.cFileName));
		} while (FindNextFileW(find, &found));
		FindClose(find);
	}
	SetWindowTextW(combo, text.c_str());
}

// The names of TranslationFormat in the ini, in its order.
constexpr const wchar_t *FormatNames[] = {L"generic", L"translategemma", L"plamo"};
// And in the dialog.
constexpr const wchar_t *FormatLabels[] = {L"汎用（指示文）", L"TranslateGemma", L"PLaMo 3 Translate"};

void Show(HWND dialog, const SettingsDialog &self, const PluginSettings &s)
{
	SetDlgItemTextW(dialog, IDC_DIRECTORY, s.Directory.c_str());
	SetDlgItemTextW(dialog, IDC_MODEL, s.Model.c_str());
	ListModels(dialog, self);
	const auto &t = s.Translation;
	CheckDlgButton(dialog, IDC_TRANSLATE, t.Enabled ? BST_CHECKED : BST_UNCHECKED);
	SendDlgItemMessageW(dialog, IDC_FORMAT, CB_SETCURSEL, static_cast<WPARAM>(t.Format), 0);
	SetDlgItemInt(dialog, IDC_MINIMUM, t.MinimumMs, FALSE);
	CheckDlgButton(dialog, IDC_BOTH, t.Both ? BST_CHECKED : BST_UNCHECKED);
	SetDlgItemInt(dialog, IDC_PORT, t.Port, FALSE);
	SetDlgItemTextW(dialog, IDC_ALIAS, t.Model.c_str());
	SetDlgItemTextW(dialog, IDC_TARGET, t.Target.c_str());
	SetDlgItemTextW(dialog, IDC_SERVER, t.Server.c_str());
	SetDlgItemTextW(dialog, IDC_SERVER_MODEL, t.ServerModel.c_str());
	SetDlgItemTextW(dialog, IDC_SERVER_ARGS, t.ServerArgs.c_str());
	SetDlgItemTextW(dialog, IDC_LANGUAGE, s.Language.c_str());
	SetDlgItemTextW(dialog, IDC_THREADS, s.Threads ? std::to_wstring(s.Threads).c_str() : L"");
	CheckDlgButton(dialog, IDC_GPU, s.Gpu ? BST_CHECKED : BST_UNCHECKED);
	SetDlgItemInt(dialog, IDC_STEP, s.StepMs, FALSE);
	SetDlgItemInt(dialog, IDC_LENGTH, s.LengthMs, FALSE);
	SetDlgItemInt(dialog, IDC_SILENCE, s.SilenceLevel, FALSE);
	CheckDlgButton(dialog, IDC_OVERLAY, s.Overlay ? BST_CHECKED : BST_UNCHECKED);
}

// Reads the controls into s. Shows what is wrong and fails on an invalid value.
bool Read(HWND dialog, PluginSettings &s)
{
	s.Model = GetText(dialog, IDC_MODEL);
	if (s.Model.empty()) {
		Refuse(dialog, IDC_MODEL, L"モデルのファイル名を入力してください。");
		return false;
	}
	s.Directory = GetText(dialog, IDC_DIRECTORY);
	s.Language = GetText(dialog, IDC_LANGUAGE);
	if (s.Language.empty() || !std::all_of(s.Language.begin(), s.Language.end(),
			[](wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); })) {
		Refuse(dialog, IDC_LANGUAGE, L"ja、en、auto などの言語コードを入力してください。");
		return false;
	}
	const int automatic = 0;
	if (!ReadNumber(dialog, IDC_THREADS, ThreadsRange, s.Threads, &automatic)
			|| !ReadNumber(dialog, IDC_STEP, StepRange, s.StepMs)
			|| !ReadNumber(dialog, IDC_LENGTH, LengthRange, s.LengthMs)
			|| !ReadNumber(dialog, IDC_SILENCE, SilenceRange, s.SilenceLevel))
		return false;
	auto &t = s.Translation;
	t.Enabled = IsDlgButtonChecked(dialog, IDC_TRANSLATE) == BST_CHECKED;
	t.Format = static_cast<TranslationFormat>(std::clamp<LRESULT>(
		SendDlgItemMessageW(dialog, IDC_FORMAT, CB_GETCURSEL, 0, 0), 0, std::size(FormatNames) - 1));
	if (!ReadNumber(dialog, IDC_MINIMUM, {0, 5000}, t.MinimumMs))
		return false;
	t.Both = IsDlgButtonChecked(dialog, IDC_BOTH) == BST_CHECKED;
	t.Model = GetText(dialog, IDC_ALIAS);
	t.Target = GetText(dialog, IDC_TARGET);
	if (!ReadNumber(dialog, IDC_PORT, {1, 65535}, t.Port))
		return false;
	if (t.Model.empty() || t.Model.size() >= MAX_PATH || t.Model.find(L'"') != std::wstring::npos) {
		Refuse(dialog, IDC_ALIAS, L"llama-server のモデル名を入力してください。");
		return false;
	}
	if (t.Target.empty() || t.Target.size() > 16 || t.Target.find_first_not_of(
			L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-") != std::wstring::npos) {
		Refuse(dialog, IDC_TARGET, L"ja、en などの言語コードを入力してください。");
		return false;
	}
	// The plugin quotes the paths on the command line, so they cannot contain
	// quotes. The arguments are passed as they are.
	auto readServer = [&](int id, std::wstring &value, bool required, const wchar_t *message) {
		value = GetText(dialog, id);
		if ((required && value.empty()) || value.size() >= MAX_PATH
				|| (id != IDC_SERVER_ARGS && value.find(L'"') != std::wstring::npos)) {
			Refuse(dialog, id, message);
			return false;
		}
		return true;
	};
	if (!readServer(IDC_SERVER, t.Server, false, L"llama-server.exe のパスを入力してください。空欄なら起動しません。")
			|| !readServer(IDC_SERVER_MODEL, t.ServerModel, !t.Server.empty(), L"翻訳に使う GGUF モデルのパスを入力してください。")
			|| !readServer(IDC_SERVER_ARGS, t.ServerArgs, false, L"引数が長すぎます。"))
		return false;
	s.Gpu = IsDlgButtonChecked(dialog, IDC_GPU) == BST_CHECKED;
	s.Overlay = IsDlgButtonChecked(dialog, IDC_OVERLAY) == BST_CHECKED;
	return true;
}

void BrowseModel(HWND dialog, const SettingsDialog &self)
{
	const auto directory = ModelDirectory(dialog, self);
	wchar_t file[MAX_PATH] = L"";
	OPENFILENAMEW open{sizeof(open)};
	open.hwndOwner = dialog;
	open.lpstrFile = file;
	open.nMaxFile = MAX_PATH;
	open.lpstrFilter = L"音声認識モデル (*.bin;*.gguf)\0*.bin;*.gguf\0すべてのファイル\0*.*\0";
	open.lpstrInitialDir = directory.c_str();
	open.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
	if (!GetOpenFileNameW(&open))
		return;
	// A file in the folder is stored by its name, so that the folder can move.
	std::wstring path(file);
	const auto prefix = JoinPath(directory, L"");
	if (path.size() > prefix.size() && !_wcsnicmp(path.c_str(), prefix.c_str(), prefix.size())
			&& path.find(L'\\', prefix.size()) == std::wstring::npos)
		path.erase(0, prefix.size());
	SetDlgItemTextW(dialog, IDC_MODEL, path.c_str());
}

// For llama-server and its model. Stored as chosen, with the full path.
void BrowseFile(HWND dialog, int id, const wchar_t *filter)
{
	wchar_t file[MAX_PATH] = L"";
	const auto current = GetText(dialog, id);
	if (current.size() < MAX_PATH)
		wcscpy_s(file, current.c_str());
	OPENFILENAMEW open{sizeof(open)};
	open.hwndOwner = dialog;
	open.lpstrFile = file;
	open.nMaxFile = MAX_PATH;
	open.lpstrFilter = filter;
	open.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
	if (GetOpenFileNameW(&open))
		SetDlgItemTextW(dialog, id, file);
}

void BrowseDirectory(HWND dialog, const SettingsDialog &self)
{
	IFileOpenDialog *picker = nullptr;
	if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker))))
		return;
	DWORD options = 0;
	picker->GetOptions(&options);
	picker->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
	IShellItem *start = nullptr;
	if (SUCCEEDED(SHCreateItemFromParsingName(ModelDirectory(dialog, self).c_str(), nullptr, IID_PPV_ARGS(&start)))) {
		picker->SetFolder(start);
		start->Release();
	}
	IShellItem *item = nullptr;
	if (SUCCEEDED(picker->Show(dialog)) && SUCCEEDED(picker->GetResult(&item))) {
		PWSTR path = nullptr;
		if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
			// The default folder is stored as empty, so that it follows the plugin.
			SetDlgItemTextW(dialog, IDC_DIRECTORY, _wcsicmp(path, self.DefaultDirectory.c_str()) ? path : L"");
			CoTaskMemFree(path);
			ListModels(dialog, self);
		}
		item->Release();
	}
	picker->Release();
}
}

void PluginSettings::Load(const std::wstring &ini)
{
	EnsureUtf16Ini(ini, true);
	auto text = [&](const wchar_t *key, const std::wstring &fallback) {
		std::wstring value(MAX_PATH, L'\0');
		for (;;) {
			const DWORD copied = GetPrivateProfileStringW(Section, key, fallback.c_str(),
				value.data(), static_cast<DWORD>(value.size()), ini.c_str());
			if (copied + 1 < value.size() || value.size() >= 65536) {
				value.resize(copied);
				return value;
			}
			value.resize(value.size() * 2);
		}
	};
	auto number = [&](const wchar_t *key, int fallback) {
		const auto raw = text(key, L"");
		if (raw.empty())
			return fallback;
		wchar_t *end = nullptr;
		errno = 0;
		const long long parsed = std::wcstoll(raw.c_str(), &end, 10);
		if (end == raw.c_str())
			return fallback;
		// Text after the number is ignored, as GetPrivateProfileInt does ("2000 ; ms").
		if (errno == ERANGE || parsed > INT_MAX)
			return INT_MAX;
		if (parsed < INT_MIN)
			return INT_MIN;
		return static_cast<int>(parsed);
	};
	const PluginSettings defaults;
	Model = text(L"Model", defaults.Model);
	VadModel = text(L"VadModel", defaults.VadModel);
	Directory = text(L"Directory", L"");
	Translation.Enabled = number(L"Translate", 0) != 0;
	// TranslateGemma=1 of earlier versions, unless TranslationFormat is there.
	Translation.Format = number(L"TranslateGemma", 0) ? TranslationFormat::TranslateGemma : TranslationFormat::Generic;
	const auto format = text(L"TranslationFormat", L"");
	for (size_t i = 0; i < std::size(FormatNames); ++i)
		if (!_wcsicmp(format.c_str(), FormatNames[i]))
			Translation.Format = static_cast<TranslationFormat>(i);
	Translation.MinimumMs = Clamp(number(L"MinimumCaptionMs", defaults.Translation.MinimumMs), {0, 5000});
	Translation.Both = number(L"ShowOriginal", 0) != 0;
	Translation.Port = Clamp(number(L"TranslationPort", 8080), {1, 65535});
	Translation.Model = text(L"TranslationModel", defaults.Translation.Model);
	Translation.Target = text(L"TargetLanguage", defaults.Translation.Target);
	Translation.Server = text(L"TranslationServer", L"");
	Translation.ServerModel = text(L"TranslationServerModel", L"");
	Translation.ServerArgs = text(L"TranslationServerArgs", defaults.Translation.ServerArgs);
	Language = text(L"Language", defaults.Language);
	Threads = number(L"Threads", 0);
	if (Threads)
		Threads = Clamp(Threads, ThreadsRange);
	Gpu = number(L"Gpu", 1) != 0;
	StepMs = Clamp(number(L"StepMs", defaults.StepMs), StepRange);
	LengthMs = Clamp(number(L"LengthMs", defaults.LengthMs), LengthRange);
	SilenceLevel = Clamp(number(L"SilenceLevel", defaults.SilenceLevel), SilenceRange);
	Overlay = number(L"Overlay", 1) != 0;
}

bool PluginSettings::Save(const std::wstring &ini) const
{
	CreateDefaultIni(ini); // Keeps the file UTF-16, so that non-ASCII paths survive.
	EnsureUtf16Ini(ini, false);
	auto write = [&](const wchar_t *key, const std::wstring &value) {
		// Empty deletes the key, so that the default applies.
		return WritePrivateProfileStringW(Section, key, value.empty() ? nullptr : value.c_str(), ini.c_str()) != FALSE;
	};
	bool ok = write(L"Model", Model);
	ok &= write(L"VadModel", VadModel == PluginSettings().VadModel ? L"" : VadModel);
	ok &= write(L"Directory", Directory);
	ok &= write(L"Translate", Translation.Enabled ? L"1" : L"0");
	ok &= write(L"TranslationFormat", FormatNames[static_cast<size_t>(Translation.Format)]);
	ok &= write(L"TranslateGemma", L""); // Replaced by TranslationFormat
	ok &= write(L"MinimumCaptionMs", std::to_wstring(Translation.MinimumMs));
	ok &= write(L"ShowOriginal", Translation.Both ? L"1" : L"0");
	ok &= write(L"TranslationPort", std::to_wstring(Translation.Port));
	ok &= write(L"TranslationModel", Translation.Model);
	ok &= write(L"TargetLanguage", Translation.Target);
	ok &= write(L"TranslationServer", Translation.Server);
	ok &= write(L"TranslationServerModel", Translation.ServerModel);
	// An explicit empty value means no extra arguments. A missing key uses the defaults.
	// Reading strips a pair of quotes around the value: add one for it to strip.
	auto args = Translation.ServerArgs;
	if (args.size() >= 2 && args.front() == args.back() && (args.front() == L'"' || args.front() == L'\''))
		args = L'"' + args + L'"';
	ok &= WritePrivateProfileStringW(Section, L"TranslationServerArgs", args.c_str(), ini.c_str()) != FALSE;
	ok &= write(L"Language", Language);
	ok &= write(L"Threads", Threads ? std::to_wstring(Threads) : L"");
	ok &= write(L"Gpu", Gpu ? L"1" : L"0");
	ok &= write(L"StepMs", std::to_wstring(StepMs));
	ok &= write(L"LengthMs", std::to_wstring(LengthMs));
	ok &= write(L"SilenceLevel", std::to_wstring(SilenceLevel));
	ok &= write(L"Overlay", Overlay ? L"1" : L"0");
	return ok;
}

RecognizerSettings PluginSettings::Resolve(const std::wstring &defaultDirectory) const
{
	RecognizerSettings s;
	s.Directory = Directory.empty() ? defaultDirectory : Directory;
	s.Model = IsRelativePath(Model) ? JoinPath(s.Directory, Model) : Model;
	s.VadModel = IsRelativePath(VadModel) ? JoinPath(s.Directory, VadModel) : VadModel;
	s.Translation = Translation;
	for (auto *path : {&s.Translation.Server, &s.Translation.ServerModel})
		if (!path->empty() && IsRelativePath(*path))
			*path = JoinPath(s.Directory, *path);
	s.Language.clear();
	for (wchar_t c : Language) { // Language codes are ASCII ("ja", "en", "auto").
		if (c < 0x80) // whisper.cpp knows them in lower case only.
			s.Language += static_cast<char>(c >= L'A' && c <= L'Z' ? c - L'A' + L'a' : c);
	}
	const int cores = static_cast<int>(std::thread::hardware_concurrency());
	s.Threads = Threads ? Threads : std::clamp(cores / 2, 1, 8);
	s.Gpu = Gpu;
	s.StepMs = StepMs;
	s.LengthMs = LengthMs;
	s.SilenceLevel = SilenceLevel / 10000.0f;
	return s;
}

bool PluginSettings::SameRecognition(const PluginSettings &other) const
{
	return Translation == other.Translation && Model == other.Model && VadModel == other.VadModel
		&& Directory == other.Directory && Language == other.Language
		&& Threads == other.Threads && Gpu == other.Gpu && StepMs == other.StepMs
		&& LengthMs == other.LengthMs && SilenceLevel == other.SilenceLevel;
}

void CreateDefaultIni(const std::wstring &path)
{
	// Keep the values in sync with PluginSettings.
	static const wchar_t content[] =
		L"\uFEFF[Settings]\r\n"
		L"; モデルのファイル名。相対パスは Directory からの位置\r\n"
		L"Model=ggml-large-v3-turbo-q5_0.bin\r\n"
		L"; Parakeet (parakeet*.gguf) で発話の区間を見つける Silero VAD のモデル\r\n"
		L";VadModel=silero-vad-309K-v6.2-F32.gguf\r\n"
		L"; whisper.dll とモデルのあるフォルダー。既定はプラグインと同じ場所の WhisperCaption\r\n"
		L";Directory=D:\\whisper\r\n"
		L"; 認識する言語。auto で自動判定\r\n"
		L"Language=ja\r\n"
		L"; 推論スレッド数。既定は論理コア数の半分（最大 8）\r\n"
		L";Threads=4\r\n"
		L"; GPU を使うか（GPU 対応でビルドした DLL のみ有効）\r\n"
		L"Gpu=1\r\n"
		L"; 推論の間隔 (ms)。短いほど途中結果が速く出ますが負荷が上がります\r\n"
		L"StepMs=1500\r\n"
		L"; 発話の区切りがなくても確定する長さ (ms)\r\n"
		L"LengthMs=10000\r\n"
		L"; 無音とみなす音量 (RMS × 10000)。BGM で誤認識が多いときは上げます\r\n"
		L"SilenceLevel=100\r\n"
		L"; 字幕の初期状態 (1: 表示 / 0: 非表示)\r\n"
		L"Overlay=1\r\n"
		L"; 確定文をローカルの llama-server で翻訳する (1 で有効)\r\n"
		L"Translate=0\r\nTranslationPort=8080\r\nTranslationModel=local\r\n"
		L"; 翻訳の形式。generic: 指示文を付けて送る / translategemma: TranslateGemma / plamo: PLaMo 3 Translate\r\n"
		L"TranslationFormat=generic\r\n"
		L"; 翻訳字幕の最低表示時間 (ms、0～5000)\r\nMinimumCaptionMs=1800\r\n"
		L"TargetLanguage=ja\r\nShowOriginal=0\r\n"
		L"; llama-server.exe のパス。指定すると翻訳の開始時に起動し、終了時に止めます。相対パスは Directory からの位置\r\n"
		L";TranslationServer=D:\\llama.cpp\\llama-server.exe\r\n"
		L"; 起動するときの GGUF モデル\r\n"
		L";TranslationServerModel=D:\\models\\translategemma-4b-it-Q4_K_M.gguf\r\n"
		L"; 起動するときの追加の引数。-m、--host、--port、--alias はプラグインが付けます\r\n"
		L"TranslationServerArgs=-c 2048 -np 1 -ngl 99 --jinja\r\n";
	HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
		CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE)
		return;
	DWORD written;
	const bool ok = WriteFile(file, content, sizeof(content) - sizeof(wchar_t), &written, nullptr)
		&& written == sizeof(content) - sizeof(wchar_t);
	CloseHandle(file);
	if (!ok)
		DeleteFileW(path.c_str()); // Do not leave a truncated file behind.
}

bool IsRelativePath(const std::wstring &path)
{
	if (path.empty())
		return true;
	if (path[0] == L'\\' || path[0] == L'/')
		return false;
	return !(path.size() >= 2 && path[1] == L':');
}

INT_PTR CALLBACK MessageDialog::Proc(HWND dialog, UINT msg, WPARAM wp, LPARAM, void *context)
{
	auto &self = *static_cast<MessageDialog *>(context);
	switch (msg) {
	case WM_INITDIALOG: {
		MessageBeep(self.Question ? MB_ICONQUESTION : MB_ICONWARNING);
		const auto icon = static_cast<HICON>(LoadImageW(nullptr, self.Question ? IDI_QUESTION : IDI_WARNING,
			IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED));
		SendDlgItemMessageW(dialog, IDC_MESSAGE_ICON, STM_SETICON, reinterpret_cast<WPARAM>(icon), 0);
		SetDlgItemTextW(dialog, IDC_MESSAGE_TEXT, self.Text.c_str());
		if (self.Question) {
			SetDlgItemTextW(dialog, IDOK, L"はい(&Y)");
			SetDlgItemTextW(dialog, IDCANCEL, L"いいえ(&N)");
		} else {
			// One OK button in the place of the second one. Esc still closes.
			RECT rc;
			GetWindowRect(GetDlgItem(dialog, IDCANCEL), &rc);
			MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT *>(&rc), 2);
			SetWindowPos(GetDlgItem(dialog, IDOK), nullptr, rc.left, rc.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
			ShowWindow(GetDlgItem(dialog, IDCANCEL), SW_HIDE);
		}
		return TRUE;
	}
	case WM_COMMAND:
		switch (LOWORD(wp)) {
		case IDOK:
		case IDCANCEL:
			EndDialog(dialog, LOWORD(wp));
			return TRUE;
		}
		break;
	}
	return FALSE;
}

INT_PTR CALLBACK SettingsDialog::Proc(HWND dialog, UINT msg, WPARAM wp, LPARAM, void *context)
{
	auto &self = *static_cast<SettingsDialog *>(context);
	switch (msg) {
	case WM_INITDIALOG: {
		for (auto language : {L"ja", L"en", L"auto", L"zh", L"ko"})
			SendDlgItemMessageW(dialog, IDC_LANGUAGE, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(language));
		for (auto label : FormatLabels)
			SendDlgItemMessageW(dialog, IDC_FORMAT, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
		SendDlgItemMessageW(dialog, IDC_SERVER, EM_SETCUEBANNER, TRUE,
			reinterpret_cast<LPARAM>(L"空欄: 起動済みのサーバーに接続"));
		for (int id : {IDC_SERVER, IDC_SERVER_MODEL, IDC_SERVER_ARGS})
			SendDlgItemMessageW(dialog, id, EM_SETLIMITTEXT, MAX_PATH - 1, 0);
		const auto hint = L"既定: " + self.DefaultDirectory;
		SendDlgItemMessageW(dialog, IDC_DIRECTORY, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(hint.c_str()));
		SendDlgItemMessageW(dialog, IDC_THREADS, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"自動"));
		for (int id : {IDC_THREADS, IDC_STEP, IDC_LENGTH, IDC_SILENCE, IDC_PORT})
			SendDlgItemMessageW(dialog, id, EM_SETLIMITTEXT, 5, 0);
		SendDlgItemMessageW(dialog, IDC_MINIMUM, EM_SETLIMITTEXT, 4, 0);
		Show(dialog, self, self.Settings);
		return TRUE;
	}
	case WM_COMMAND:
		switch (LOWORD(wp)) {
		case IDC_MODEL_BROWSE:
			BrowseModel(dialog, self);
			return TRUE;
		case IDC_SERVER_BROWSE:
			BrowseFile(dialog, IDC_SERVER, L"llama-server (llama-server.exe)\0llama-server.exe\0実行ファイル (*.exe)\0*.exe\0");
			return TRUE;
		case IDC_SERVER_MODEL_BROWSE:
			BrowseFile(dialog, IDC_SERVER_MODEL, L"GGUF モデル (*.gguf)\0*.gguf\0すべてのファイル\0*.*\0");
			return TRUE;
		case IDC_DIRECTORY_BROWSE:
			BrowseDirectory(dialog, self);
			return TRUE;
		case IDC_DIRECTORY:
			if (HIWORD(wp) == EN_KILLFOCUS)
				ListModels(dialog, self);
			return TRUE;
		case IDC_DEFAULTS:
			Show(dialog, self, PluginSettings{});
			return TRUE;
		case IDOK: {
			// Keys the dialog does not show, such as VadModel, keep their values.
			PluginSettings settings = self.Settings;
			if (Read(dialog, settings)) {
				self.Settings = settings;
				EndDialog(dialog, IDOK);
			}
			return TRUE;
		}
		case IDCANCEL:
			EndDialog(dialog, IDCANCEL);
			return TRUE;
		}
		break;
	}
	return FALSE;
}
