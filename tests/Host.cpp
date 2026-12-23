// Minimal TVTest host for the whisper.cpp integration test. No tuner required.
// Usage: Host.exe <16 kHz mono 16-bit WAV> <expected word>
//        Host.exe --init-only
//        Host.exe --settings
// Run in a folder containing WhisperCaption.tvtp, WhisperCaption.ini and the
// WhisperCaption folder with whisper.dll, ggml*.dll and the model.
// --init-only loads, initializes and finalizes the plugin without enabling
// it, so it needs only WhisperCaption.tvtp (whisper.dll is delay-loaded).
// --settings drives the settings dialog and checks the ini it saves. It needs
// WhisperCaption.tvtp and a WhisperCaption folder with a.bin, b.bin and the
// GGUF files of tests/settings.cmake.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>
#include "TVTestPlugin.h"
#include "resource.h"
#include "CaptionTiming.h"
#include "WebVtt.h"
#include "AudioBuffer.h"

using namespace TVTest;
static EventCallbackFunc Event;
static AudioCallbackFunc Audio;
static void *EventData, *AudioData;
static int PanelShown = -1; // Last PANEL_ITEM_STATE_ENABLED set by the plugin, -1 if never set
// The side bar command: registered with an icon, and its last state.
static bool PauseCommandIconized = false;
static int PauseCommandIconBits = 0;
static int PauseCommandState = -1;

// The settings dialog: the test script run once it is shown, by DialogScript().
static const ShowDialogInfo *Dialog;
static void (*Script)(HWND);
constexpr UINT WM_SCRIPT = WM_APP + 100;

static std::wstring g_ReadOnlyCleanupPath;
static void CleanupReadOnly()
{
	if (!g_ReadOnlyCleanupPath.empty()) {
		SetFileAttributesW(g_ReadOnlyCleanupPath.c_str(), FILE_ATTRIBUTE_NORMAL);
		g_ReadOnlyCleanupPath.clear();
	}
}
#define CHECK(x) do { if (!(x)) { CleanupReadOnly(); fprintf(stderr, "FAILED: %s (line %d)\n", #x, __LINE__); exit(1); } } while (0)

static LRESULT CALLBACK Callback(PluginParam *, MessageCode message, LPARAM fn, LPARAM data)
{
	if (message == MESSAGE_SETEVENTCALLBACK) {
		Event = reinterpret_cast<EventCallbackFunc>(fn);
		EventData = reinterpret_cast<void *>(data);
	} else if (message == MESSAGE_REGISTERPLUGINCOMMAND) {
		auto &info = *reinterpret_cast<const PluginCommandInfo *>(fn);
		if (info.ID == 1) {
			BITMAP bm{};
			PauseCommandIconized = (info.Flags & PLUGIN_COMMAND_FLAG_ICONIZE) != 0;
			if (info.hbmIcon && GetObject(info.hbmIcon, sizeof(bm), &bm) && bm.bmBits)
				PauseCommandIconBits = bm.bmBitsPixel;
			PauseCommandState = static_cast<int>(info.State);
		}
	} else if (message == MESSAGE_SETPLUGINCOMMANDSTATE) {
		if (fn == 1)
			PauseCommandState = static_cast<int>(data);
	} else if (message == MESSAGE_SETPANELITEM) {
		auto &info = *reinterpret_cast<const PanelItemSetInfo *>(fn);
		if ((info.Mask & PANEL_ITEM_SET_INFO_MASK_STATE) && (info.StateMask & PANEL_ITEM_STATE_ENABLED))
			PanelShown = (info.State & PANEL_ITEM_STATE_ENABLED) != 0;
	} else if (message == MESSAGE_SETAUDIOCALLBACK) {
		Audio = reinterpret_cast<AudioCallbackFunc>(fn);
		AudioData = reinterpret_cast<void *>(data);
	} else if (message == MESSAGE_SHOWDIALOG) {
		// Like TVTest: a modal dialog that forwards to the plugin's procedure.
		Dialog = reinterpret_cast<const ShowDialogInfo *>(fn);
		return DialogBoxParamW(Dialog->hinst, Dialog->pszTemplate, Dialog->hwndOwner,
			[](HWND dialog, UINT msg, WPARAM wp, LPARAM lp) -> INT_PTR {
				if (msg == WM_INITDIALOG)
					PostMessageW(dialog, WM_SCRIPT, 0, 0);
				if (msg == WM_SCRIPT) {
					Script(dialog);
					return TRUE;
				}
				return Dialog->pMessageFunc(dialog, msg, wp, lp, Dialog->pClientData);
			}, 0);
	}
	return TRUE;
}

// Reads the data chunk of a 16 kHz mono 16-bit PCM WAV file.
static std::vector<short> ReadWav(const wchar_t *path)
{
	std::ifstream file(path, std::ios::binary);
	char riff[12];
	CHECK(file.read(riff, 12) && !memcmp(riff, "RIFF", 4) && !memcmp(riff + 8, "WAVE", 4));
	for (;;) {
		char id[4];
		unsigned size;
		CHECK(file.read(id, 4) && file.read(reinterpret_cast<char *>(&size), 4));
		if (!memcmp(id, "fmt ", 4)) {
			CHECK(size >= 16);
			std::vector<char> fmt(size);
			CHECK(file.read(fmt.data(), size));
			CHECK(*reinterpret_cast<short *>(&fmt[0]) == 1 && *reinterpret_cast<short *>(&fmt[2]) == 1
				&& *reinterpret_cast<int *>(&fmt[4]) == 16000 && *reinterpret_cast<short *>(&fmt[14]) == 16);
		} else if (!memcmp(id, "data", 4)) {
			std::vector<short> pcm(size / 2);
			CHECK(file.read(reinterpret_cast<char *>(pcm.data()), size));
			return pcm;
		} else {
			file.seekg(static_cast<std::streamoff>(size) + (size & 1), std::ios::cur);
			CHECK(file.good());
		}
	}
}

static std::wstring Text(HWND panel, int id)
{
	wchar_t text[4096]{};
	GetDlgItemTextW(panel, id, text, 4096);
	return text;
}

static void Print(const char *label, const std::wstring &text)
{
	char bytes[8192]{};
	WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, bytes, sizeof(bytes), nullptr, nullptr);
	fprintf(stderr, "%s: %s\n", label, bytes);
}

static void Pump(int ms)
{
	const ULONGLONG end = GetTickCount64() + ms;
	do {
		MSG msg;
		while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
			DispatchMessage(&msg);
		Sleep(5);
	} while (GetTickCount64() < end);
}

// Removes the CUDA Toolkit from the environment that the plugin searches:
// CUDA_PATH* and PATH entries with the CUDA runtime.
static void HideCuda()
{
	std::vector<std::wstring> names;
	if (auto env = GetEnvironmentStringsW()) {
		for (auto p = env; *p; p += wcslen(p) + 1) {
			const std::wstring entry(p);
			const auto eq = entry.find(L'=');
			if (eq != std::wstring::npos && eq >= 9 && _wcsnicmp(entry.c_str(), L"CUDA_PATH", 9) == 0)
				names.push_back(entry.substr(0, eq));
		}
		FreeEnvironmentStringsW(env);
	}
	for (const auto &name : names)
		SetEnvironmentVariableW(name.c_str(), nullptr);
	std::wstring path, kept;
	const DWORD needed = GetEnvironmentVariableW(L"PATH", nullptr, 0);
	if (needed > 0) {
		path.resize(needed);
		const DWORD len = GetEnvironmentVariableW(L"PATH", path.data(), needed);
		path.resize(len < needed ? len : 0);
	}
	for (size_t start = 0; start <= path.size();) {
		size_t end = path.find(L';', start);
		if (end == std::wstring::npos)
			end = path.size();
		const auto dir = path.substr(start, end - start);
		start = end + 1;
		if (dir.empty())
			continue;
		WIN32_FIND_DATAW found;
		HANDLE find = FindFirstFileW((dir + L"\\cudart64_*.dll").c_str(), &found);
		if (find != INVALID_HANDLE_VALUE)
			FindClose(find);
		else
			kept += dir + L";";
	}
	SetEnvironmentVariableW(L"PATH", kept.c_str());
	fprintf(stderr, "CUDA hidden (%zu CUDA_PATH variables)\n", names.size());
}

static std::wstring Item(HWND dialog, int id)
{
	wchar_t text[MAX_PATH]{};
	GetDlgItemTextW(dialog, id, text, MAX_PATH);
	return text;
}

// The index of the translation format chosen: 0 generic, 1 TranslateGemma, 2 PLaMo.
static LRESULT Format(HWND dialog)
{
	return SendDlgItemMessageW(dialog, IDC_FORMAT, CB_GETCURSEL, 0, 0);
}

static void Press(HWND dialog, int id)
{
	SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), reinterpret_cast<LPARAM>(GetDlgItem(dialog, id)));
}

// Seconds since midnight of a "HH:MM:SS" history line, or -1.
static int ClockSeconds(const std::wstring &line)
{
	int h, m, s;
	if (line.size() < 10 || line[2] != L':' || line[5] != L':' || line.substr(8, 2) != L"  "
			|| swscanf_s(line.c_str(), L"%2d:%2d:%2d", &h, &m, &s) != 3 || h > 23 || m > 59 || s > 59)
		return -1;
	return h * 3600 + m * 60 + s;
}

// From a to b in seconds, across midnight (treating small backward clock skew as 0).
static int Elapsed(int a, int b)
{
	const int diff = (b - a + 86400) % 86400;
	return diff >= 86395 ? 0 : diff;
}

static int NowSeconds()
{
	SYSTEMTIME now;
	GetLocalTime(&now);
	return now.wHour * 3600 + now.wMinute * 60 + now.wSecond;
}

static std::wstring IniValue(const wchar_t *ini, const wchar_t *key)
{
	wchar_t value[MAX_PATH]{};
	GetPrivateProfileStringW(L"Settings", key, L"<none>", value, MAX_PATH, ini);
	return value;
}

static int SettingsTest()
{
	CHECK(EscapeWebVtt(L"<b> &amp; -->\r\n日本語") == L"&lt;b&gt; &amp;amp; --&gt;\r\n日本語");
	AudioBuffer buffer(6);
	std::vector<short> samples;
	for (short i = 0; i < 9; ++i)
		buffer.Push(i);
	CHECK(buffer.Size() == 6 && buffer.Dropped() == 3);
	buffer.Read(samples);
	CHECK(samples == std::vector<short>({3, 4, 5, 6, 7, 8}));
	CHECK(!buffer.Dropped() && !buffer.Size());
	for (short i = 0; i < 4; ++i)
		buffer.Push(i);
	buffer.Read(samples);
	CHECK(samples.size() == 3 && buffer.Size() == 1);
	buffer.Clear();
	CHECK(!buffer.Size() && !buffer.Dropped());
	CHECK(CaptionTiming::Replayed(L"Yes", L"Yes", true, 0, 3200));
	CHECK(!CaptionTiming::Replayed(L"Yes", L"Yes", true, 3200, 3200));
	CHECK(!CaptionTiming::Replayed(L"Yes", L"Yes", false, 0, 3200));
	CHECK(!CaptionTiming::Replayed(L"Yes", L"No", true, 0, 3200));
	CHECK(CaptionTiming::SentenceEnd(L"Where is he?”"));
	CHECK(CaptionTiming::SentenceEnd(L"終了。"));
	CHECK(!CaptionTiming::SentenceEnd(L"Ask not..."));
	CHECK(!CaptionTiming::SentenceEnd(L"the next"));
	CaptionTiming::Display display;
	CHECK(display.Advance(1, 1000, 1800) && display.Next == 1);
	CHECK(!display.Advance(3, 1170, 1800));
	CHECK(!display.Advance(3, 2799, 1800));
	CHECK(display.Advance(3, 2800, 1800) && display.Next == 2);
	CHECK(display.Advance(3, 4600, 1800) && display.Next == 3);
	CHECK(!display.Advance(3, 6400, 1800));
	CHECK(display.Advance(20, 6500, 1800) && display.Next == 17);
	display = {};
	CHECK(display.Advance(5, 0, 0) && display.Next == 5);
	wchar_t path[MAX_PATH], ini[MAX_PATH];
	CHECK(GetFullPathNameW(L"WhisperCaption.tvtp", MAX_PATH, path, nullptr));
	CHECK(GetFullPathNameW(L"WhisperCaption.ini", MAX_PATH, ini, nullptr));
	HMODULE dll = LoadLibraryW(path);
	CHECK(dll);
	auto init = reinterpret_cast<BOOL (WINAPI *)(PluginParam *)>(GetProcAddress(dll, "TVTInitialize"));
	auto finish = reinterpret_cast<BOOL (WINAPI *)()>(GetProcAddress(dll, "TVTFinalize"));
	auto info = reinterpret_cast<BOOL (WINAPI *)(PluginInfo *)>(GetProcAddress(dll, "TVTGetPluginInfo"));
	PluginInfo plugin{};
	CHECK(info && info(&plugin) && (plugin.Flags & PLUGIN_FLAG_HASSETTINGS));
	PluginParam param{};
	param.Callback = Callback;
	param.hwndApp = CreateWindowW(L"STATIC", nullptr, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, nullptr, nullptr);
	CHECK(param.hwndApp && init && finish && init(&param));
	auto settings = [&] { return Event(EVENT_PLUGINSETTINGS, reinterpret_cast<LPARAM>(param.hwndApp), 0, EventData); };

	// 1. The defaults are shown, and the models of the folder are listed.
	//    An invalid value keeps the dialog open; then the edits are saved.
	static bool refused, serverRefused;
	refused = serverRefused = false;
	Script = [](HWND dialog) {
		CHECK(Item(dialog, IDC_MODEL) == L"ggml-large-v3-turbo-q5_0.bin");
		CHECK(Item(dialog, IDC_DIRECTORY).empty());
		CHECK(Item(dialog, IDC_LANGUAGE) == L"ja");
		CHECK(!IsDlgButtonChecked(dialog, IDC_TRANSLATE));
		CHECK(Format(dialog) == 0 && Item(dialog, IDC_MINIMUM) == L"1800");
		CHECK(SendDlgItemMessageW(dialog, IDC_FORMAT, CB_GETCOUNT, 0, 0) == 3);
		CHECK(Item(dialog, IDC_TARGET) == L"ja" && Item(dialog, IDC_PORT) == L"8080");
		CHECK(Item(dialog, IDC_SERVER).empty() && Item(dialog, IDC_SERVER_MODEL).empty());
		CHECK(Item(dialog, IDC_SERVER_ARGS) == L"-c 2048 -np 1 -ngl 99 --jinja");
		CHECK(Item(dialog, IDC_THREADS).empty());
		CHECK(Item(dialog, IDC_STEP) == L"1500" && Item(dialog, IDC_LENGTH) == L"10000" && Item(dialog, IDC_SILENCE) == L"100");
		CHECK(IsDlgButtonChecked(dialog, IDC_GPU) && IsDlgButtonChecked(dialog, IDC_OVERLAY));
		CHECK(SendDlgItemMessageW(dialog, IDC_MODEL, CB_GETCOUNT, 0, 0) == 3);
		CHECK(SendDlgItemMessageW(dialog, IDC_MODEL, CB_FINDSTRINGEXACT, -1, reinterpret_cast<LPARAM>(L"b.bin")) >= 0);
		CHECK(SendDlgItemMessageW(dialog, IDC_MODEL, CB_FINDSTRINGEXACT, -1, reinterpret_cast<LPARAM>(L"parakeet-test.gguf")) >= 0);
		SetDlgItemTextW(dialog, IDC_STEP, L"100");
		Press(dialog, IDOK);
		// Still open: run the rest after the dialog has handled the refusal.
		Script = [](HWND dialog) {
			refused = true;
			CHECK(GetFocus() == GetDlgItem(dialog, IDC_STEP));
			SetDlgItemTextW(dialog, IDC_STEP, L"3000");
			SetDlgItemTextW(dialog, IDC_MODEL, L"b.bin");
			SetDlgItemTextW(dialog, IDC_LANGUAGE, L"en");
			CheckDlgButton(dialog, IDC_TRANSLATE, BST_CHECKED);
			CheckDlgButton(dialog, IDC_BOTH, BST_CHECKED);
			SendDlgItemMessageW(dialog, IDC_FORMAT, CB_SETCURSEL, 2, 0); // PLaMo 3 Translate
			SetDlgItemTextW(dialog, IDC_MINIMUM, L"2300");
			SetDlgItemTextW(dialog, IDC_ALIAS, L"test-model");
			SetDlgItemTextW(dialog, IDC_TARGET, L"fr");
			SetDlgItemTextW(dialog, IDC_PORT, L"8181");
			SetDlgItemTextW(dialog, IDC_THREADS, L"4");
			CheckDlgButton(dialog, IDC_OVERLAY, BST_UNCHECKED);
			// A server to start needs its model.
			SetDlgItemTextW(dialog, IDC_SERVER, L"llama\\llama-server.exe");
			SetDlgItemTextW(dialog, IDC_SERVER_ARGS, L"-c 4096");
			Press(dialog, IDOK);
			Script = [](HWND dialog) {
				CHECK(GetFocus() == GetDlgItem(dialog, IDC_SERVER_MODEL));
				serverRefused = true;
				SetDlgItemTextW(dialog, IDC_SERVER_MODEL, L"D:\\models\\t.gguf");
				Press(dialog, IDOK);
			};
			PostMessageW(dialog, WM_SCRIPT, 0, 0);
		};
		PostMessageW(dialog, WM_SCRIPT, 0, 0);
	};
	CHECK(settings() == TRUE);
	CHECK(refused && serverRefused);
	CHECK(IniValue(ini, L"TranslationServer") == L"llama\\llama-server.exe");
	CHECK(IniValue(ini, L"TranslationServerModel") == L"D:\\models\\t.gguf");
	CHECK(IniValue(ini, L"TranslationServerArgs") == L"-c 4096");
	CHECK(IniValue(ini, L"StepMs") == L"3000");
	CHECK(IniValue(ini, L"Model") == L"b.bin");
	CHECK(IniValue(ini, L"Language") == L"en");
	CHECK(IniValue(ini, L"Translate") == L"1" && IniValue(ini, L"ShowOriginal") == L"1");
	CHECK(IniValue(ini, L"TranslationFormat") == L"plamo" && IniValue(ini, L"MinimumCaptionMs") == L"2300");
	CHECK(IniValue(ini, L"TranslateGemma") == L"<none>"); // Replaced by TranslationFormat
	CHECK(IniValue(ini, L"TranslationModel") == L"test-model");
	CHECK(IniValue(ini, L"TranslationPort") == L"8181" && IniValue(ini, L"TargetLanguage") == L"fr");
	CHECK(IniValue(ini, L"Threads") == L"4");
	CHECK(IniValue(ini, L"Overlay") == L"0");
	CHECK(IniValue(ini, L"Gpu") == L"1");
	CHECK(IniValue(ini, L"Directory") == L"<none>"); // The default folder is not written.
	{
		std::ifstream file(ini, std::ios::binary);
		CHECK(file.get() == 0xFF && file.get() == 0xFE); // Still UTF-16
	}

	// 2. The saved values are shown. "Defaults" then Cancel changes nothing.
	Script = [](HWND dialog) {
		CHECK(Item(dialog, IDC_STEP) == L"3000" && Item(dialog, IDC_MODEL) == L"b.bin");
		CHECK(Item(dialog, IDC_THREADS) == L"4" && !IsDlgButtonChecked(dialog, IDC_OVERLAY));
		CHECK(Format(dialog) == 2 && Item(dialog, IDC_MINIMUM) == L"2300");
		CHECK(Item(dialog, IDC_SERVER) == L"llama\\llama-server.exe" && Item(dialog, IDC_SERVER_ARGS) == L"-c 4096");
		Press(dialog, IDC_DEFAULTS);
		CHECK(Format(dialog) == 0 && Item(dialog, IDC_MINIMUM) == L"1800");
		CHECK(Item(dialog, IDC_SERVER).empty() && Item(dialog, IDC_SERVER_ARGS) == L"-c 2048 -np 1 -ngl 99 --jinja");
		CHECK(Item(dialog, IDC_STEP) == L"1500" && Item(dialog, IDC_THREADS).empty());
		Press(dialog, IDCANCEL);
	};
	CHECK(settings() == FALSE);
	CHECK(IniValue(ini, L"StepMs") == L"3000");

	// 3. Clearing the threads removes the key, so that the default applies.
	Script = [](HWND dialog) {
		SetDlgItemTextW(dialog, IDC_THREADS, L"");
		SetDlgItemTextW(dialog, IDC_SERVER_ARGS, L"");
		Press(dialog, IDOK);
	};
	CHECK(settings() == TRUE);
	CHECK(IniValue(ini, L"Threads") == L"<none>");
	CHECK(IniValue(ini, L"TranslationServerArgs").empty());
	Script = [](HWND dialog) {
		SetDlgItemTextW(dialog, IDC_SERVER_ARGS, L"\"--log-file\" \"D:\\my logs\\a.log\"");
		Press(dialog, IDOK);
	};
	CHECK(settings() == TRUE);
	// The profile API strips the quotes around a value. The arguments keep theirs.
	CHECK(IniValue(ini, L"TranslationServerArgs") == L"\"--log-file\" \"D:\\my logs\\a.log\"");

	// 4. A failed save is reported in the plugin's own message box.
	CHECK(SetFileAttributesW(ini, FILE_ATTRIBUTE_READONLY));
	g_ReadOnlyCleanupPath = ini;
	static bool reported;
	reported = false;
	Script = [](HWND dialog) {
		SetDlgItemTextW(dialog, IDC_STEP, L"2000");
		Script = [](HWND message) {
			CHECK(Dialog->pszTemplate == MAKEINTRESOURCEW(IDD_MESSAGE));
			CHECK(Item(message, IDC_MESSAGE_TEXT).find(L"保存できませんでした") != std::wstring::npos);
			CHECK((GetWindowLongW(GetDlgItem(message, IDOK), GWL_STYLE) & WS_VISIBLE) && !(GetWindowLongW(GetDlgItem(message, IDCANCEL), GWL_STYLE) & WS_VISIBLE));
			reported = true;
			Press(message, IDOK);
		};
		Press(dialog, IDOK);
	};
	CHECK(settings() == TRUE);
	CHECK(reported);
	CHECK(SetFileAttributesW(ini, FILE_ATTRIBUTE_NORMAL));
	g_ReadOnlyCleanupPath.clear();

	CHECK(finish());
	DestroyWindow(param.hwndApp);
	FreeLibrary(dll);
	fprintf(stderr, "PASSED\n");
	return 0;
}

int wmain(int argc, wchar_t **argv)
{
	if (argc == 2 && !wcscmp(argv[1], L"--settings"))
		return SettingsTest();
	if (argc == 2 && !wcscmp(argv[1], L"--init-only")) {
		// A relative path would be searched for next to Host.exe first.
		wchar_t path[MAX_PATH];
		CHECK(GetFullPathNameW(L"WhisperCaption.tvtp", MAX_PATH, path, nullptr));
		HMODULE dll = LoadLibraryW(path);
		CHECK(dll);
		auto init = reinterpret_cast<BOOL (WINAPI *)(PluginParam *)>(GetProcAddress(dll, "TVTInitialize"));
		auto finish = reinterpret_cast<BOOL (WINAPI *)()>(GetProcAddress(dll, "TVTFinalize"));
		PluginParam param{};
		param.Callback = Callback;
		param.hwndApp = CreateWindowW(L"STATIC", nullptr, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, nullptr, nullptr);
		CHECK(param.hwndApp && init && finish && init(&param));
		CHECK(PanelShown == 0); // The panel is hidden until the plugin is enabled.
		// The side bar command, disabled until the plugin is enabled.
		CHECK(PauseCommandIconized && PauseCommandIconBits == 24);
		CHECK(PauseCommandState == PLUGIN_COMMAND_STATE_DISABLED);
		CHECK(finish());
		DestroyWindow(param.hwndApp);
		FreeLibrary(dll);
		fprintf(stderr, "PASSED\n");
		return 0;
	}
	// argv[3]: "gpu" or "cpu", the device that the status must show. "cpu" also
	// hides the CUDA runtime, like on a PC without it.
	CHECK(argc == 3 || argc == 4);
	SetConsoleOutputCP(CP_UTF8);
	std::wstring device;
	const bool cancel = argc == 4 && !wcscmp(argv[3], L"mock-cancel");
	const bool mock = cancel || (argc == 4 && !wcscmp(argv[3], L"mock"));
	if (argc == 4 && !mock) {
		device = !wcscmp(argv[3], L"cpu") ? L" (CPU)" : L" (GPU)";
		if (device == L" (CPU)")
			HideCuda();
	}
	const auto recognizing = L"認識中" + device;
	const auto mono = ReadWav(argv[1]);
	const std::wstring expected(argv[2]);

	// TVTest delivers 48 kHz stereo. Upsample by repetition; the plugin's
	// low-pass filter removes the images above 8 kHz.
	std::vector<short> stereo;
	for (short s : mono)
		for (int i = 0; i < 6; ++i)
			stereo.push_back(s);
	std::vector<short> silence(48000 * 2 * 3);

	wchar_t path[MAX_PATH];
	CHECK(GetFullPathNameW(L"WhisperCaption.tvtp", MAX_PATH, path, nullptr));
	HMODULE dll = LoadLibraryW(path);
	CHECK(dll);
	auto init = reinterpret_cast<BOOL (WINAPI *)(PluginParam *)>(GetProcAddress(dll, "TVTInitialize"));
	auto finish = reinterpret_cast<BOOL (WINAPI *)()>(GetProcAddress(dll, "TVTFinalize"));
	PluginParam param{};
	param.Callback = Callback;
	param.hwndApp = CreateWindowW(L"STATIC", nullptr, WS_POPUP, -30000, -30000, 500, 300, nullptr, nullptr, nullptr, nullptr);
	CHECK(param.hwndApp && init && finish && init(&param));
	WNDCLASSW video{};
	video.lpfnWndProc = DefWindowProcW;
	video.lpszClassName = L"TVTest Video Container";
	video.hInstance = GetModuleHandle(nullptr);
	CHECK(RegisterClassW(&video));
	CHECK(CreateWindowW(video.lpszClassName, nullptr, WS_CHILD | WS_VISIBLE,
		0, 0, 500, 300, param.hwndApp, nullptr, video.hInstance, nullptr));
	ShowWindow(param.hwndApp, SW_SHOWNOACTIVATE);
	PanelItemCreateEventInfo panel{};
	panel.EventInfo.Event = PANEL_ITEM_EVENT_CREATE;
	panel.ItemRect = {0, 0, 500, 300};
	panel.hwndParent = param.hwndApp;
	CHECK(Event(EVENT_PANELITEM_NOTIFY, reinterpret_cast<LPARAM>(&panel), 0, EventData));
	// A history box two lines high, so that it scrolls.
	HWND edit = GetDlgItem(panel.hwndItem, 102);
	MoveWindow(edit, 0, 30, 500, 40, TRUE);
	auto firstLine = [&] { return SendMessage(edit, EM_GETFIRSTVISIBLELINE, 0, 0); };
	CHECK(PanelShown == 0);
	CHECK(Event(EVENT_PLUGINENABLE, TRUE, 0, EventData) && Audio);
	CHECK(PanelShown == 1);
	CHECK(PauseCommandState == PLUGIN_COMMAND_STATE_NONE);

	// Wait for the model to load.
	auto isRecognizing = [&] { return Text(panel.hwndItem, 101).rfind(recognizing, 0) == 0; };
	for (int i = 0; i < 600 && !isRecognizing(); ++i)
		Pump(100);
	Print("status", Text(panel.hwndItem, 101));
	CHECK(isRecognizing());

	// Feed 100 ms packets in real time.
	const size_t packet = 4800 * 2;
	bool sawPartial = false;
	auto feed = [&](std::vector<short> &pcm) {
		for (size_t pos = 0; pos < pcm.size(); pos += packet) {
			const size_t n = min(packet, pcm.size() - pos);
			Audio(pcm.data() + pos, static_cast<DWORD>(n / 2), 2, AudioData);
			Pump(100);
			sawPartial |= !Text(panel.hwndItem, 103).empty();
		}
	};
	auto count = [&](const std::wstring &history) {
		size_t found = 0;
		for (size_t at = history.find(expected); at != std::wstring::npos; at = history.find(expected, at + 1))
			++found;
		return found;
	};
	// Speech, then silence until the expected word is added to the history.
	auto transcribe = [&] {
		const size_t start = count(Text(panel.hwndItem, 102));
		feed(stereo);
		std::wstring history;
		for (int i = 0; i < 20 && count(history = Text(panel.hwndItem, 102)) == start; ++i)
			feed(silence);
		Print("history", history);
		CHECK(count(history) > start);
		CHECK(Text(panel.hwndItem, 103).empty()); // Partial cleared after the commit
		return history;
	};

	if (mock) {
		if (cancel) {
			auto translating = [&] { return Text(panel.hwndItem, 101).find(L"翻訳中") != std::wstring::npos; };
			// Cancel the first request at once: a small model commits a caption long
			// before the speech ends, and the mock server answers after 4 seconds.
			for (size_t pos = 0; pos < stereo.size() && !translating(); pos += packet) {
				std::vector<short> part(stereo.begin() + pos, stereo.begin() + min(pos + packet, stereo.size()));
				feed(part);
			}
			for (int i = 0; i < 20 && !translating(); ++i)
				feed(silence);
			CHECK(translating());
			Press(panel.hwndItem, 108);
			Pump(300);
			const auto history = Text(panel.hwndItem, 102);
			Print("history after cancel", history);
			CHECK(!history.empty() && history.find(L"翻訳テスト") == std::wstring::npos);
			CHECK(Event(EVENT_PLUGINENABLE, FALSE, 0, EventData) && !Audio);
			CHECK(finish());
			DestroyWindow(param.hwndApp);
			FreeLibrary(dll);
			return 0;
		}
		const auto history = transcribe();
		const bool fallback = expected == L"country";
		CHECK((history.find(L"翻訳テスト") == std::wstring::npos) == fallback);
		CHECK((Text(panel.hwndItem, 101).find(L"翻訳失敗") != std::wstring::npos) == fallback);
		if (!fallback) {
			// The 翻訳 check box: switched off, the history stays and the next
			// caption is the source. It is saved in the ini.
			constexpr int translation = 108;
			wchar_t ini[MAX_PATH];
			CHECK(GetFullPathNameW(L"WhisperCaption.ini", MAX_PATH, ini, nullptr));
			Press(panel.hwndItem, translation);
			CHECK(IniValue(ini, L"Translate") == L"0");
			const size_t before = history.size();
			feed(stereo);
			std::wstring after;
			for (int i = 0; i < 20 && (after = Text(panel.hwndItem, 102)).find(L"country", before) == std::wstring::npos; ++i)
				feed(silence);
			Print("history after switching off", after.substr(before));
			CHECK(after.compare(0, before, history) == 0);
			CHECK(after.find(L"country", before) != std::wstring::npos);
			CHECK(after.find(L"翻訳テスト", before) == std::wstring::npos);
			// Switched on again. A server the plugin starts is ready in a moment.
			Press(panel.hwndItem, translation);
			CHECK(IniValue(ini, L"Translate") == L"1");
			Pump(300); // The panel shows the status on the plugin's timer.
			// A server the plugin starts (--launch) answers /health with 503 for a
			// second: the plugin waits for it, not a cached answer of the stopped one.
			// A server started by someone else needs no wait.
			const auto server = IniValue(ini, L"TranslationServer");
			Print("status while starting", Text(panel.hwndItem, 101));
			CHECK((Text(panel.hwndItem, 101).find(L"起動中") != std::wstring::npos) == (server != L"<none>" && !server.empty()));
			for (int i = 0; i < 100 && Text(panel.hwndItem, 101).find(L"起動中") != std::wstring::npos; ++i)
				Pump(100);
			Print("status after switching on", Text(panel.hwndItem, 101));
			CHECK(Text(panel.hwndItem, 101).find(L"起動") == std::wstring::npos);
			CHECK(Text(panel.hwndItem, 102).compare(0, after.size(), after) == 0);
		}
		CHECK(Event(EVENT_PLUGINENABLE, FALSE, 0, EventData) && !Audio);
		CHECK(finish());
		DestroyWindow(param.hwndApp);
		FreeLibrary(dll);
		return 0;
	}

	for (int session = 1; session <= 2; ++session) {
		if (session == 2) {
			Event(EVENT_CHANNELCHANGE, 0, 0, EventData);
			Pump(200);
			CHECK(Text(panel.hwndItem, 102).empty()); // History is per session.
		}
		sawPartial = false;
		const auto history = transcribe();
		// The local time when it was heard: within the last two minutes.
		const int heard = ClockSeconds(history);
		Print("heard at", history.substr(0, 8));
		CHECK(heard >= 0 && Elapsed(heard, NowSeconds()) <= 120);
		CHECK(firstLine() > 0); // Follows the end while it is shown
		fprintf(stderr, "session %d ok (partial seen: %s)\n", session, sawPartial ? "yes" : "no");
	}

	// Pause: speech is ignored and the history is kept.
	HWND pause = GetDlgItem(panel.hwndItem, 107);
	const auto before = Text(panel.hwndItem, 102);
	SendMessage(pause, BM_CLICK, 0, 0);
	Pump(200);
	CHECK(Text(panel.hwndItem, 101) == L"一時停止中");
	CHECK(Text(panel.hwndItem, 107) == L"再開");
	CHECK(PauseCommandState == PLUGIN_COMMAND_STATE_CHECKED); // Side bar
	sawPartial = false;
	feed(stereo);
	feed(silence);
	CHECK(!sawPartial && Text(panel.hwndItem, 102) == before);
	fprintf(stderr, "pause ok\n");

	// Resume: recognition continues in the same session. Reading the start of
	// the history with some text selected, which new lines must not disturb.
	SendMessage(edit, WM_VSCROLL, SB_TOP, 0);
	SendMessage(edit, EM_SETSEL, 3, 9);
	CHECK(firstLine() == 0);
	CHECK(Event(EVENT_COMMAND, 1, 0, EventData)); // Resume from the side bar
	Pump(200);
	CHECK(isRecognizing());
	CHECK(Text(panel.hwndItem, 107) == L"一時停止");
	CHECK(PauseCommandState == PLUGIN_COMMAND_STATE_NONE);
	const auto after = transcribe();
	CHECK(after.rfind(before, 0) == 0);
	DWORD start = 0, end = 0;
	SendMessage(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
	CHECK(firstLine() == 0 && start == 3 && end == 9);
	// The paused time (over 10 s of speech and silence) counts in the time stamps.
	const auto added = after.substr(before.size());
	Print("resumed at", added.substr(0, 8));
	// The clock goes on while paused (over 10 s of speech and silence).
	const auto lastLine = before.rfind(L"\r\n", before.size() - 3);
	const int pausedAt = ClockSeconds(before.substr(lastLine == std::wstring::npos ? 0 : lastLine + 2));
	CHECK(pausedAt >= 0 && ClockSeconds(added) >= 0 && Elapsed(pausedAt, ClockSeconds(added)) >= 10);
	fprintf(stderr, "resume ok\n");

	// Changing a recognition setting while there is history asks before
	// restarting: いいえ keeps the history, はい restarts with none.
	static bool asked;
	auto change = [&](int answer, int stepChange) {
		static int Answer, StepChange;
		Answer = answer;
		StepChange = stepChange;
		asked = false;
		Script = [](HWND dialog) {
			wchar_t step[16];
			swprintf_s(step, L"%d", GetDlgItemInt(dialog, IDC_STEP, nullptr, FALSE) + StepChange);
			SetDlgItemTextW(dialog, IDC_STEP, step);
			Script = [](HWND message) {
				CHECK(Dialog->pszTemplate == MAKEINTRESOURCEW(IDD_MESSAGE));
				CHECK(Item(message, IDOK) == L"はい(&Y)" && Item(message, IDCANCEL) == L"いいえ(&N)");
				asked = true;
				Press(message, Answer);
			};
			Press(dialog, IDOK);
		};
		CHECK(Event(EVENT_PLUGINSETTINGS, reinterpret_cast<LPARAM>(param.hwndApp), 0, EventData) == TRUE);
		CHECK(asked);
		Pump(200);
	};
	change(IDCANCEL, 100);
	change(IDCANCEL, 0); // The declined change still waits, so OK alone asks again.
	CHECK(Text(panel.hwndItem, 102) == after && isRecognizing());
	change(IDOK, 100);
	CHECK(Text(panel.hwndItem, 102).empty());
	for (int i = 0; i < 600 && !isRecognizing(); ++i)
		Pump(100);
	CHECK(isRecognizing());
	fprintf(stderr, "settings restart ok\n");

	CHECK(Event(EVENT_PLUGINENABLE, FALSE, 0, EventData) && !Audio);
	CHECK(PanelShown == 0);
	CHECK(PauseCommandState == PLUGIN_COMMAND_STATE_DISABLED);
	CHECK(finish());
	fprintf(stderr, "finalized\n");
	DestroyWindow(param.hwndApp);
	FreeLibrary(dll);
	fprintf(stderr, "PASSED\n");
}
