#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <algorithm>
#include <fstream>
#include <iterator>
#include "Recognizer.h"
#define TVTEST_PLUGIN_CLASS_IMPLEMENT
#pragma warning(push)
#pragma warning(disable: 4100)
#include "TVTestPlugin.h"
#pragma warning(pop)

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "uxtheme.lib")

namespace {
constexpr wchar_t WindowClass[] = L"TVTest WhisperCaption";
enum { Status = 101, History, Partial, Overlay, Save, Clear, Pause };
// The plugin command shown in TVTest's side bar.
enum { CommandPause = 1 };
// Left to right in the bottom row of the panel.
constexpr int Buttons[] = {Overlay, Pause, Save, Clear};

std::wstring Timestamp(std::wstring time, bool vtt)
{
	if (time.find(L':') == 1)
		time.insert(0, 1, L'0');
	auto dot = time.find(L'.');
	if (dot == std::wstring::npos) {
		dot = time.size();
		time += L'.';
	}
	time[dot] = vtt ? L'.' : L',';
	time.resize(dot + 4, L'0');
	return time;
}

// Moves each channel of a color by n, clamped to 0..255.
COLORREF Shift(COLORREF color, int n)
{
	auto c = [n](int v) { return static_cast<BYTE>(std::clamp(v + n, 0, 255)); };
	return RGB(c(GetRValue(color)), c(GetGValue(color)), c(GetBValue(color)));
}

void SaveTranscript(HWND owner, const Transcript transcript)
{
	wchar_t file[MAX_PATH] = L"WhisperCaption";
	OPENFILENAMEW dialog{sizeof(dialog)};
	dialog.hwndOwner = owner;
	dialog.lpstrFile = file;
	dialog.nMaxFile = MAX_PATH;
	dialog.lpstrFilter = L"テキスト (*.txt)\0*.txt\0SubRip (*.srt)\0*.srt\0WebVTT (*.vtt)\0*.vtt\0";
	dialog.lpstrDefExt = L"txt";
	dialog.nFilterIndex = 1;
	dialog.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
	if (!GetSaveFileNameW(&dialog))
		return;

	std::wstring content;
	if (dialog.nFilterIndex == 1) {
		content = transcript.History;
	} else {
		const bool vtt = dialog.nFilterIndex == 3;
		if (vtt)
			content = L"WEBVTT\r\n\r\n";
		size_t index = 0;
		for (const auto &cue : transcript.Cues) {
			if (!vtt)
				content += std::to_wstring(++index) + L"\r\n";
			content += Timestamp(cue.Start, vtt) + L" --> " + Timestamp(cue.End, vtt)
				+ L"\r\n" + cue.Text + L"\r\n\r\n";
		}
	}
	const int length = static_cast<int>(content.size());
	std::string bytes(WideCharToMultiByte(CP_UTF8, 0, content.data(), length, nullptr, 0, nullptr, nullptr), '\0');
	WideCharToMultiByte(CP_UTF8, 0, content.data(), length, bytes.data(), static_cast<int>(bytes.size()), nullptr, nullptr);
	std::ofstream output(file, std::ios::binary);
	output << bytes;
	output.close();
	if (!output)
		MessageBoxW(owner, L"保存できませんでした。", L"WhisperCaption", MB_ICONERROR);
}

class WhisperCaption final : public TVTest::CTVTestPlugin {
	Recognizer m_Client;
	Transcript m_Text;
	HWND m_Panel = nullptr, m_Overlay = nullptr, m_Video = nullptr;
	bool m_Enabled = false, m_Show = true, m_Paused = false;
	RecognizerSettings m_Settings;
	ULONGLONG m_Expires = 0;
	int m_FontSize = 0;
	HFONT m_Font = nullptr, m_PanelFont = nullptr;
	// The panel follows TVTest's panel colors, so it is dark in dark mode.
	COLORREF m_PanelText = 0, m_PanelBack = 0;
	HBRUSH m_PanelBrush = nullptr;
	// What the history edit shows: m_Text.History up to this length, of this session.
	unsigned m_ShownSession = ~0u;
	size_t m_ShownLength = 0;
	bool m_Dark = false;

public:
	bool GetPluginInfo(TVTest::PluginInfo *info) override
	{
		info->Type = TVTest::PLUGIN_TYPE_NORMAL;
		info->Flags = TVTest::PLUGIN_FLAG_NONE;
		info->pszPluginName = L"WhisperCaption";
		info->pszCopyright = L"";
		info->pszDescription = L"whisper.cpp で音声を文字起こしします。";
		return true;
	}

	bool Initialize() override
	{
		LoadSettings();

		WNDCLASSW wc{};
		wc.lpfnWndProc = WindowProc;
		wc.hInstance = g_hinstDLL;
		wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
		wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
		wc.lpszClassName = WindowClass;
		if (!RegisterClassW(&wc))
			return false;

		TVTest::PanelItemInfo panel{};
		panel.Size = sizeof(panel);
		panel.Style = TVTest::PANEL_ITEM_STYLE_NEEDFOCUS;
		panel.pszIDText = L"WhisperCaption";
		panel.pszTitle = L"文字起こし";
		if (!m_pApp->RegisterPanelItem(&panel) || !m_pApp->SetEventCallback(Event, this)) {
			UnregisterClassW(WindowClass, g_hinstDLL);
			return false;
		}
		ShowPanel(false); // Until the plugin is enabled.
		RegisterPauseCommand();
		return true;
	}

	bool Finalize() override
	{
		Disable();
		if (m_Panel)
			DestroyWindow(m_Panel);
		UnregisterClassW(WindowClass, g_hinstDLL);
		if (m_PanelBrush)
			DeleteObject(m_PanelBrush);
		m_PanelBrush = nullptr;
		return true;
	}

private:
	// WhisperCaption.ini next to the plugin. whisper.dll, ggml*.dll and the
	// model live in the WhisperCaption folder next to the plugin.
	void LoadSettings()
	{
		wchar_t file[MAX_PATH]{};
		const DWORD size = GetModuleFileNameW(g_hinstDLL, file, MAX_PATH);
		if (!size || size >= MAX_PATH)
			return;
		const std::wstring module(file);
		const auto ini = module.substr(0, module.rfind(L'.')) + L".ini";
		if (GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES)
			CreateDefaultIni(ini);
		auto text = [&](LPCWSTR key, LPCWSTR fallback) {
			wchar_t value[MAX_PATH]{};
			GetPrivateProfileStringW(L"Settings", key, fallback, value, MAX_PATH, ini.c_str());
			return std::wstring(value);
		};
		auto number = [&](LPCWSTR key, int fallback) {
			return static_cast<int>(GetPrivateProfileIntW(L"Settings", key, fallback, ini.c_str()));
		};

		m_Show = number(L"Overlay", 1) != 0;
		auto &s = m_Settings;
		s.Directory = text(L"Directory", (module.substr(0, module.rfind(L'\\')) + L"\\WhisperCaption").c_str());
		s.Model = text(L"Model", L"ggml-large-v3-turbo-q5_0.bin");
		if (PathIsRelative(s.Model))
			s.Model = s.Directory + L"\\" + s.Model;
		const auto language = text(L"Language", L"ja");
		s.Language.clear();
		for (wchar_t c : language) { // Language codes are ASCII ("ja", "en", "auto").
			if (c < 0x80)
				s.Language += static_cast<char>(c);
		}
		const int cores = static_cast<int>(std::thread::hardware_concurrency());
		s.Threads = std::clamp(number(L"Threads", std::clamp(cores / 2, 1, 8)), 1, 64);
		s.Gpu = number(L"Gpu", 1) != 0;
		s.StepMs = std::clamp(number(L"StepMs", s.StepMs), 500, 10000);
		s.LengthMs = std::clamp(number(L"LengthMs", s.LengthMs), 2000, 30000);
		s.SilenceLevel = std::clamp(number(L"SilenceLevel", 100), 0, 10000) / 10000.0f;
	}

	// Writes WhisperCaption.ini with the defaults and a comment for each key,
	// so that users can find and edit the settings. Keep the values in sync
	// with the fallbacks in LoadSettings(). UTF-16 with a BOM, so that the
	// profile APIs read non-ASCII paths correctly. An existing file is never
	// overwritten, and a failure (e.g. a read-only Plugins folder) is ignored:
	// the defaults apply anyway.
	static void CreateDefaultIni(const std::wstring &path)
	{
		static const wchar_t content[] =
			L"\uFEFF[Settings]\r\n"
			L"; モデルのファイル名。相対パスは Directory からの位置\r\n"
			L"Model=ggml-large-v3-turbo-q5_0.bin\r\n"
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
			L"Overlay=1\r\n";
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

	static bool PathIsRelative(const std::wstring &path)
	{
		return !(path.size() >= 2 && (path[1] == L':' || (path[0] == L'\\' && path[1] == L'\\')));
	}

	void Disable()
	{
		if (m_Enabled)
			m_pApp->SetAudioCallback(nullptr);
		m_Enabled = false;
		m_Paused = false;
		m_Client.Stop();
		if (m_Overlay)
			DestroyWindow(m_Overlay);
		if (m_Font)
			DeleteObject(m_Font);
		m_Font = nullptr;
		m_FontSize = 0;
		m_Expires = 0;
		m_Text = {};
		UpdatePauseCommand();
		RefreshPanel();
	}

	bool Enable()
	{
		m_Overlay = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT,
			WindowClass, nullptr, WS_POPUP, 0, 0, 0, 0, m_pApp->GetAppWindow(), nullptr, g_hinstDLL, this);
		if (!m_Overlay)
			return false;
		SetLayeredWindowAttributes(m_Overlay, 0, 220, LWA_ALPHA);
		try {
			m_Client.Start(m_Settings);
		} catch (...) {
			Disable();
			return false;
		}
		if (!SetTimer(m_Overlay, 1, 80, nullptr) || !m_pApp->SetAudioCallback(Audio, this)) {
			Disable();
			return false;
		}
		m_Enabled = true;
		UpdatePauseCommand();
		return true;
	}

	// 文字起こし一時停止 in TVTest's side bar (added in the side bar settings).
	// Checked while paused, disabled while the plugin is disabled.
	void RegisterPauseCommand()
	{
		int dpi = m_pApp->GetDPIFromWindow(m_pApp->GetAppWindow());
		int width = 0;
		if (!m_pApp->GetStyleValuePixels(L"side-bar.item.icon.width", dpi > 0 ? dpi : 96, &width) || width <= 0)
			width = 16;
		TVTest::PluginCommandInfo command{};
		command.Size = sizeof(command);
		command.Flags = TVTest::PLUGIN_COMMAND_FLAG_ICONIZE;
		command.State = TVTest::PLUGIN_COMMAND_STATE_DISABLED;
		command.ID = CommandPause;
		command.pszText = L"Pause";
		command.pszName = L"文字起こし一時停止";
		command.pszDescription = L"文字起こしを一時停止・再開します";
		command.hbmIcon = CreatePauseIcon(width <= 16 ? 16 : 32);
		m_pApp->RegisterPluginCommand(&command);
		if (command.hbmIcon)
			DeleteObject(command.hbmIcon); // TVTest keeps its own copy.
	}

	// A pause sign (two bars). TVTest uses a 24-bit icon as a mask: the blue
	// channel is the opacity, and it is drawn in the side bar's color.
	static HBITMAP CreatePauseIcon(int size)
	{
		BITMAPINFO info{};
		info.bmiHeader = {sizeof(info.bmiHeader), size, size, 1, 24, BI_RGB}; // Bottom-up, as TVTest expects
		void *bits = nullptr;
		HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
		if (!bitmap)
			return nullptr;
		HDC dc = CreateCompatibleDC(nullptr);
		auto old = SelectObject(dc, bitmap);
		RECT all{0, 0, size, size};
		FillRect(dc, &all, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
		const int bar = size * 5 / 16, gap = size / 8, top = size * 3 / 16, bottom = size - top;
		const int left = (size - bar * 2 - gap) / 2;
		RECT bars[] = {{left, top, left + bar, bottom}, {left + bar + gap, top, left + bar * 2 + gap, bottom}};
		for (const auto &r : bars)
			FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
		SelectObject(dc, old);
		DeleteDC(dc);
		return bitmap;
	}

	void UpdatePauseCommand()
	{
		m_pApp->SetPluginCommandState(CommandPause, !m_Enabled ? TVTest::PLUGIN_COMMAND_STATE_DISABLED
			: m_Paused ? TVTest::PLUGIN_COMMAND_STATE_CHECKED : TVTest::PLUGIN_COMMAND_STATE_NONE);
	}

	void TogglePause()
	{
		if (!m_Enabled)
			return;
		m_Paused = !m_Paused;
		m_Client.SetPaused(m_Paused);
		UpdatePauseCommand();
		RefreshPanel();
	}

	// The panel tab is shown only while the plugin is enabled. Showing it also
	// brings it to the front.
	void ShowPanel(bool show)
	{
		TVTest::PanelItemSetInfo panel{};
		panel.Size = sizeof(panel);
		panel.Mask = TVTest::PANEL_ITEM_SET_INFO_MASK_STATE;
		panel.StateMask = TVTest::PANEL_ITEM_STATE_ENABLED | (show ? TVTest::PANEL_ITEM_STATE_ACTIVE : 0);
		panel.State = show ? panel.StateMask : 0;
		m_pApp->SetPanelItem(&panel);
	}

	static LRESULT CALLBACK Audio(short *data, DWORD frames, int channels, void *context)
	{
		static_cast<WhisperCaption *>(context)->m_Client.Push(data, frames, channels);
		return 0;
	}

	static LRESULT CALLBACK Event(TVTest::EventCode event, LPARAM param, LPARAM, void *context)
	{
		auto &self = *static_cast<WhisperCaption *>(context);
		switch (event) {
		case TVTest::EVENT_PLUGINENABLE: {
			bool ok = true;
			if (param)
				ok = self.m_Enabled || self.Enable();
			else
				self.Disable();
			self.ShowPanel(self.m_Enabled);
			return ok;
		}
		case TVTest::EVENT_DRIVERCHANGE:
		case TVTest::EVENT_CHANNELCHANGE:
		case TVTest::EVENT_SERVICECHANGE:
		case TVTest::EVENT_AUDIOSTREAMCHANGE:
		case TVTest::EVENT_RESET:
			if (self.m_Enabled)
				self.m_Client.Reset();
			break;
		case TVTest::EVENT_COMMAND:
			if (param == CommandPause) {
				self.TogglePause();
				return TRUE;
			}
			break;
		case TVTest::EVENT_COLORCHANGE:
			self.UpdateColors();
			break;
		case TVTest::EVENT_PANELITEM_NOTIFY:
			if (reinterpret_cast<TVTest::PanelItemEventInfo *>(param)->Event == TVTest::PANEL_ITEM_EVENT_CREATE) {
				auto &item = *reinterpret_cast<TVTest::PanelItemCreateEventInfo *>(param);
				const RECT &r = item.ItemRect;
				item.hwndItem = CreateWindowExW(0, WindowClass, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
					r.left, r.top, r.right - r.left, r.bottom - r.top, item.hwndParent, nullptr, g_hinstDLL, &self);
				return item.hwndItem != nullptr;
			}
			break;
		}
		return FALSE;
	}

	void CreatePanel(HWND hwnd)
	{
		m_Panel = hwnd;
		m_PanelFont = CreateFontW(-MulDiv(10, GetDpiForWindow(hwnd), 72), 0, 0, 0, FW_NORMAL,
			FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, DEFAULT_QUALITY, 0, L"Yu Gothic UI");
		auto control = [&](int id, LPCWSTR cls, LPCWSTR label, DWORD style) {
			HWND child = CreateWindowExW(0, cls, label, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
				hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_hinstDLL, nullptr);
			SendMessage(child, WM_SETFONT, reinterpret_cast<WPARAM>(m_PanelFont), FALSE);
		};
		control(Status, L"STATIC", L"", SS_CENTERIMAGE);
		control(History, L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL);
		SendDlgItemMessageW(hwnd, History, EM_SETLIMITTEXT, 0, 0); // No 32K limit on the history
		m_ShownSession = ~0u;
		control(Partial, L"STATIC", L"", SS_NOPREFIX);
		// Owner-drawn: the themed controls ignore the panel colors.
		control(Overlay, L"BUTTON", L"字幕", BS_OWNERDRAW | WS_TABSTOP);
		control(Pause, L"BUTTON", L"一時停止", BS_OWNERDRAW | WS_TABSTOP);
		control(Save, L"BUTTON", L"保存", BS_OWNERDRAW | WS_TABSTOP);
		control(Clear, L"BUTTON", L"クリア", BS_OWNERDRAW | WS_TABSTOP);
		UpdateColors();
		RefreshPanel();
	}

	void UpdateColors()
	{
		m_PanelText = m_pApp->GetColor(L"PanelText");
		m_PanelBack = m_pApp->GetColor(L"PanelBack");
		m_Dark = 3 * GetRValue(m_PanelBack) + 6 * GetGValue(m_PanelBack) + GetBValue(m_PanelBack) < 1280;
		if (m_PanelBrush)
			DeleteObject(m_PanelBrush);
		m_PanelBrush = CreateSolidBrush(m_PanelBack);
		if (!m_Panel)
			return;
		// Dark scroll bar for the history.
		SetWindowTheme(GetDlgItem(m_Panel, History), m_Dark ? L"DarkMode_Explorer" : nullptr, nullptr);
		RedrawWindow(m_Panel, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
	}

	// Draws the buttons in the panel colors. Overlay is drawn as a check box.
	void DrawButton(const DRAWITEMSTRUCT &item)
	{
		HDC dc = item.hDC;
		RECT r = item.rcItem;
		const int dpi = GetDpiForWindow(item.hwndItem);
		const int sign = m_Dark ? 1 : -1; // Lighter on dark panels, darker on light ones.
		const bool disabled = (item.itemState & ODS_DISABLED) != 0;
		const bool pressed = (item.itemState & ODS_SELECTED) != 0;
		const COLORREF border = Shift(m_PanelBack, sign * 70);
		const COLORREF text = disabled ? Shift(m_PanelBack, sign * 80) : m_PanelText;
		auto fill = [dc](const RECT &area, COLORREF color) {
			HBRUSH brush = CreateSolidBrush(color);
			FillRect(dc, &area, brush);
			DeleteObject(brush);
		};
		auto frame = [dc](const RECT &area, COLORREF color) {
			HBRUSH brush = CreateSolidBrush(color);
			FrameRect(dc, &area, brush);
			DeleteObject(brush);
		};
		fill(r, m_PanelBack);
		RECT label = r;
		UINT format = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX;
		if (item.CtlID == Overlay) {
			const int size = MulDiv(13, dpi, 96), x = r.left + MulDiv(6, dpi, 96);
			const int y = (r.top + r.bottom - size) / 2;
			RECT box{x, y, x + size, y + size};
			fill(box, Shift(m_PanelBack, sign * (pressed ? 25 : 12)));
			frame(box, border);
			if (m_Show) {
				HPEN pen = CreatePen(PS_SOLID, std::max(1, size / 7), text);
				auto old = SelectObject(dc, pen);
				const POINT check[] = {
					{x + size * 2 / 10, y + size / 2},
					{x + size * 4 / 10, y + size * 7 / 10},
					{x + size * 8 / 10, y + size * 3 / 10}};
				Polyline(dc, check, 3);
				SelectObject(dc, old);
				DeleteObject(pen);
			}
			label.left = box.right + MulDiv(6, dpi, 96);
			format |= DT_LEFT;
		} else {
			const int inset = MulDiv(2, dpi, 96);
			InflateRect(&r, -inset, -inset);
			fill(r, disabled ? m_PanelBack : Shift(m_PanelBack, sign * (pressed ? 30 : 15)));
			frame(r, border);
			label = r;
			format |= DT_CENTER;
		}
		auto font = SelectObject(dc, m_PanelFont);
		SetBkMode(dc, TRANSPARENT);
		SetTextColor(dc, text);
		const auto caption = GetLabel(item.hwndItem);
		DrawTextW(dc, caption.c_str(), -1, &label, format);
		RECT focus = r;
		if (item.CtlID == Overlay) { // Just around the label, like a standard check box.
			RECT extent{};
			DrawTextW(dc, caption.c_str(), -1, &extent, DT_SINGLELINE | DT_NOPREFIX | DT_CALCRECT);
			const int pad = MulDiv(2, dpi, 96), height = extent.bottom - extent.top;
			focus = {label.left - pad, (label.top + label.bottom - height) / 2 - pad,
				label.left + extent.right + pad, (label.top + label.bottom + height) / 2 + pad};
		} else {
			InflateRect(&focus, -MulDiv(3, dpi, 96), -MulDiv(3, dpi, 96));
		}
		SelectObject(dc, font);
		if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT)) {
			SetTextColor(dc, m_PanelText);
			DrawFocusRect(dc, &focus);
		}
	}

	static std::wstring GetLabel(HWND hwnd)
	{
		std::wstring label(GetWindowTextLengthW(hwnd) + 1, L'\0');
		label.resize(GetWindowTextW(hwnd, label.data(), static_cast<int>(label.size())));
		return label;
	}

	void RefreshPanel()
	{
		if (!m_Panel)
			return;
		SetDlgItemTextW(m_Panel, Status, m_Enabled ? m_Text.Status.c_str() : L"WhisperCaption 停止中");
		SetDlgItemTextW(m_Panel, Partial, m_Text.Partial.c_str());
		EnableWindow(GetDlgItem(m_Panel, Save), !m_Text.Cues.empty());
		EnableWindow(GetDlgItem(m_Panel, Clear), m_Enabled);
		EnableWindow(GetDlgItem(m_Panel, Pause), m_Enabled);
		const wchar_t *pause = m_Paused ? L"再開" : L"一時停止";
		if (GetLabel(GetDlgItem(m_Panel, Pause)) != pause) // Avoid redrawing on every update.
			SetDlgItemTextW(m_Panel, Pause, pause);
		UpdateHistory();
	}

	// Appends only the new lines, so that a long history stays cheap to update.
	// Follows the end only when it was already shown, and keeps the selection,
	// so that older lines can be read and copied while recognition goes on.
	void UpdateHistory()
	{
		HWND edit = GetDlgItem(m_Panel, History);
		const auto &history = m_Text.History;
		if (m_Text.Session != m_ShownSession || history.size() < m_ShownLength) {
			SetWindowTextW(edit, history.c_str());
			SendMessage(edit, WM_VSCROLL, SB_BOTTOM, 0);
			m_ShownSession = m_Text.Session;
			m_ShownLength = history.size();
			return;
		}
		if (history.size() == m_ShownLength)
			return;
		SCROLLINFO scroll{sizeof(scroll), SIF_POS | SIF_PAGE | SIF_RANGE};
		const bool bottom = !GetScrollInfo(edit, SB_VERT, &scroll)
			|| scroll.nPos + static_cast<int>(scroll.nPage) > scroll.nMax;
		DWORD start, end;
		SendMessage(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
		const auto first = SendMessage(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
		SendMessage(edit, WM_SETREDRAW, FALSE, 0);
		const int length = GetWindowTextLengthW(edit);
		SendMessage(edit, EM_SETSEL, length, length);
		SendMessage(edit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(history.c_str() + m_ShownLength));
		SendMessage(edit, EM_SETSEL, start, end);
		if (bottom)
			SendMessage(edit, WM_VSCROLL, SB_BOTTOM, 0);
		else
			SendMessage(edit, EM_LINESCROLL, 0, first - SendMessage(edit, EM_GETFIRSTVISIBLELINE, 0, 0));
		SendMessage(edit, WM_SETREDRAW, TRUE, 0);
		InvalidateRect(edit, nullptr, TRUE);
		m_ShownLength = history.size();
	}

	static BOOL CALLBACK FindVideo(HWND child, LPARAM result)
	{
		wchar_t name[128];
		if (IsWindowVisible(child) && GetClassNameW(child, name, 128) && !wcscmp(name, L"TVTest Video Container")) {
			*reinterpret_cast<HWND *>(result) = child;
			return FALSE;
		}
		return TRUE;
	}

	void Update()
	{
		Transcript next;
		if (m_Client.Poll(next)) {
			if (next.Last != m_Text.Last || next.Partial != m_Text.Partial) {
				m_Expires = GetTickCount64() + 5000;
				InvalidateRect(m_Overlay, nullptr, FALSE);
			}
			m_Text = std::move(next);
			RefreshPanel();
		}
		if (!m_Show || GetTickCount64() >= m_Expires || (m_Text.Last.empty() && m_Text.Partial.empty())) {
			ShowWindow(m_Overlay, SW_HIDE);
			return;
		}
		if (!IsWindowVisible(m_Video)) {
			m_Video = nullptr;
			EnumChildWindows(m_pApp->GetAppWindow(), FindVideo, reinterpret_cast<LPARAM>(&m_Video));
			if (!m_Video) {
				EnumThreadWindows(GetCurrentThreadId(), [](HWND top, LPARAM result) -> BOOL {
					EnumChildWindows(top, FindVideo, result);
					return !*reinterpret_cast<HWND *>(result);
				}, reinterpret_cast<LPARAM>(&m_Video));
			}
		}
		RECT r;
		HWND root = GetAncestor(m_Video, GA_ROOT);
		if (!root || IsIconic(root) || !GetWindowRect(m_Video, &r) || IsRectEmpty(&r)) {
			ShowWindow(m_Overlay, SW_HIDE);
			return;
		}
		// Keep the main window as owner. The fullscreen window is temporary.
		if (root == GetForegroundWindow() && GetWindow(root, GW_HWNDPREV) != m_Overlay)
			SetWindowPos(m_Overlay, HWND_TOP, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
		const int height = r.bottom - r.top;
		const int size = std::clamp(height / 22, 12, 80);
		if (size != m_FontSize) {
			if (m_Font)
				DeleteObject(m_Font);
			m_Font = CreateFontW(-size, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
				0, 0, ANTIALIASED_QUALITY, 0, L"Yu Gothic UI");
			m_FontSize = size;
		}
		const int margin = (r.right - r.left) / 20;
		SetWindowPos(m_Overlay, nullptr, r.left + margin, r.bottom - height / 12 - size * 3,
			r.right - r.left - margin * 2, size * 3, SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
	}

	void Paint(HWND hwnd)
	{
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(hwnd, &ps);
		RECT r;
		GetClientRect(hwnd, &r);
		FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
		auto old = SelectObject(dc, m_Font);
		SetBkMode(dc, TRANSPARENT);
		const int mid = r.bottom / 2;
		auto line = [&](const std::wstring &text, int y, COLORREF color) {
			RECT area{6, y, r.right - 6, y + mid};
			SetTextColor(dc, color);
			DrawTextW(dc, text.c_str(), -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		};
		const int width = std::max(1L, (r.right - 12) / std::max(1, m_FontSize));
		auto tail = [width](const std::wstring &text) {
			return text.substr(text.size() > size_t(width) ? text.size() - width : 0);
		};
		if (m_Text.Partial.empty() && m_Text.Last.size() > size_t(width)) {
			line(tail(m_Text.Last.substr(0, m_Text.Last.size() - width)), 0, RGB(255, 255, 255));
			line(tail(m_Text.Last), mid, RGB(255, 255, 255));
		} else {
			line(tail(m_Text.Last), m_Text.Partial.empty() ? mid / 2 : 0, RGB(255, 255, 255));
			line(tail(m_Text.Partial), mid, RGB(255, 226, 120));
		}
		SelectObject(dc, old);
		EndPaint(hwnd, &ps);
	}

	static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
	{
		auto self = reinterpret_cast<WhisperCaption *>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
		if (msg == WM_NCCREATE) {
			self = static_cast<WhisperCaption *>(reinterpret_cast<CREATESTRUCT *>(lp)->lpCreateParams);
			SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
		}
		if (!self)
			return DefWindowProc(hwnd, msg, wp, lp);
		if (msg == WM_CREATE && (GetWindowLongPtr(hwnd, GWL_STYLE) & WS_CHILD))
			self->CreatePanel(hwnd);
		if (hwnd == self->m_Panel) {
			switch (msg) {
			case WM_SIZE: {
				int w = LOWORD(lp), h = HIWORD(lp);
				int row = MulDiv(26, GetDpiForWindow(hwnd), 96);
				MoveWindow(GetDlgItem(hwnd, Status), 4, 0, w - 8, row, TRUE);
				MoveWindow(GetDlgItem(hwnd, History), 0, row, w, std::max(0, h - 4 * row), TRUE);
				MoveWindow(GetDlgItem(hwnd, Partial), 4, h - 3 * row, w - 8, 2 * row, TRUE);
				const int n = static_cast<int>(std::size(Buttons));
				for (int i = 0; i < n; ++i)
					MoveWindow(GetDlgItem(hwnd, Buttons[i]), i * w / n, h - row, (i + 1) * w / n - i * w / n, row, TRUE);
				return 0;
			}
			case WM_COMMAND:
				switch (LOWORD(wp)) {
				case Overlay:
					// An owner-drawn button reports a quick second click as a double click.
					if (HIWORD(wp) == BN_CLICKED || HIWORD(wp) == BN_DOUBLECLICKED) {
						self->m_Show = !self->m_Show;
						InvalidateRect(reinterpret_cast<HWND>(lp), nullptr, FALSE);
					}
					break;
				case Pause:
					if (HIWORD(wp) == BN_CLICKED || HIWORD(wp) == BN_DOUBLECLICKED)
						self->TogglePause();
					break;
				case Save:
					if (HIWORD(wp) == BN_CLICKED)
						SaveTranscript(hwnd, self->m_Text);
					break;
				case Clear:
					if (HIWORD(wp) == BN_CLICKED)
						self->m_Client.Reset();
					break;
				}
				return 0;
			case WM_ERASEBKGND: {
				RECT r;
				GetClientRect(hwnd, &r);
				FillRect(reinterpret_cast<HDC>(wp), &r, self->m_PanelBrush);
				return 1;
			}
			case WM_CTLCOLORSTATIC: // The read-only history edit sends this too.
			case WM_CTLCOLOREDIT:
				SetTextColor(reinterpret_cast<HDC>(wp), self->m_PanelText);
				SetBkColor(reinterpret_cast<HDC>(wp), self->m_PanelBack);
				return reinterpret_cast<LRESULT>(self->m_PanelBrush);
			case WM_DRAWITEM:
				self->DrawButton(*reinterpret_cast<DRAWITEMSTRUCT *>(lp));
				return TRUE;
			case WM_NCDESTROY:
				DeleteObject(self->m_PanelFont);
				self->m_PanelFont = nullptr;
				self->m_Panel = nullptr;
				break;
			}
		} else {
			switch (msg) {
			case WM_TIMER: self->Update(); return 0;
			case WM_PAINT: self->Paint(hwnd); return 0;
			case WM_ERASEBKGND: return 1;
			case WM_NCHITTEST: return HTTRANSPARENT;
			case WM_NCDESTROY: self->m_Overlay = nullptr; break;
			}
		}
		return DefWindowProc(hwnd, msg, wp, lp);
	}
};
}

TVTest::CTVTestPlugin *CreatePluginClass()
{
	return new WhisperCaption;
}
