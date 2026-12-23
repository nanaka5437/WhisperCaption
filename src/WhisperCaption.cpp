#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <algorithm>
#include <climits>
#include <fstream>
#include <iterator>
#include "Recognizer.h"
#include "Settings.h"
#include "CaptionTiming.h"
#include "WebVtt.h"
#include "resource.h"
#define TVTEST_PLUGIN_CLASS_IMPLEMENT
#pragma warning(push)
#pragma warning(disable: 4100)
#include "TVTestPlugin.h"
#pragma warning(pop)

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "uxtheme.lib")

namespace {
constexpr wchar_t WindowClass[] = L"TVTest WhisperCaption";
enum { Status = 101, History, Partial, Overlay, Save, Clear, Pause, Translation };
// The plugin command shown in TVTest's side bar.
enum { CommandPause = 1 };
// Left to right in the bottom row of the panel.
constexpr int Buttons[] = {Overlay, Translation, Pause, Save, Clear};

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

// Returns false only when writing failed; true when saved or canceled.
bool SaveTranscript(HWND owner, const Transcript transcript)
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
		return true;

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
				+ L"\r\n" + (vtt ? EscapeWebVtt(cue.Text) : cue.Text) + L"\r\n\r\n";
		}
	}
	if (content.size() > static_cast<size_t>(INT_MAX))
		return false;
	std::string bytes;
	if (!content.empty()) {
		const int length = static_cast<int>(content.size());
		const int needed = WideCharToMultiByte(CP_UTF8, 0, content.data(), length, nullptr, 0, nullptr, nullptr);
		if (needed <= 0)
			return false;
		bytes.resize(static_cast<size_t>(needed));
		if (WideCharToMultiByte(CP_UTF8, 0, content.data(), length, bytes.data(), needed, nullptr, nullptr) != needed)
			return false;
	}
	std::ofstream output(file, std::ios::binary);
	output << bytes;
	output.close();
	return !!output;
}

class WhisperCaption final : public TVTest::CTVTestPlugin {
	Recognizer m_Client;
	Transcript m_Text;
	HWND m_Panel = nullptr, m_Overlay = nullptr, m_Video = nullptr;
	bool m_Translating = false;
	int m_MinimumMs = 0;
	CaptionTiming::Display m_Display;
	std::wstring m_Caption;
	bool m_Enabled = false, m_Show = true, m_Paused = false;
	RecognizerSettings m_Settings;
	PluginSettings m_Stored;  // As in the ini
	PluginSettings m_Running; // What the recognition was started with
	std::wstring m_Ini, m_DefaultDirectory;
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
		info->Flags = TVTest::PLUGIN_FLAG_HASSETTINGS;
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
		m_Ini = module.substr(0, module.rfind(L'.')) + L".ini";
		m_DefaultDirectory = module.substr(0, module.rfind(L'\\')) + L"\\WhisperCaption";
		CreateDefaultIni(m_Ini); // Only when there is none, so that users find the settings.
		m_Stored.Load(m_Ini);
		m_Settings = m_Stored.Resolve(m_DefaultDirectory);
		m_Show = m_Stored.Overlay;
	}

	// The settings dialog, from TVTest's plugin settings. Saves to the ini.
	// Recognition settings apply at once by restarting the recognition.
	bool ShowSettings(HWND owner)
	{
		SettingsDialog dialog{m_Stored, m_DefaultDirectory};
		TVTest::ShowDialogInfo info{};
		info.Size = sizeof(info);
		info.hinst = g_hinstDLL;
		info.pszTemplate = MAKEINTRESOURCEW(IDD_SETTINGS);
		info.pMessageFunc = SettingsDialog::Proc;
		info.pClientData = &dialog;
		info.hwndOwner = owner ? owner : m_pApp->GetAppWindow();
		if (m_pApp->ShowDialog(&info) != IDOK)
			return false;
		if (!m_Ini.empty() && !dialog.Settings.Save(m_Ini))
			ShowMessage(info.hwndOwner, L"設定を保存できませんでした。\n" + m_Ini, false);
		// Switching the translation alone does not need a restart.
		auto compared = dialog.Settings;
		compared.Translation.Enabled = m_Running.Translation.Enabled;
		// Not with m_Stored: it has changes that were declined and still wait.
		const bool restart = m_Enabled && !compared.SameRecognition(m_Running);
		m_Stored = dialog.Settings;
		if (restart) {
			if (m_Text.Cues.empty() || ShowMessage(info.hwndOwner,
					L"設定を反映するため、認識をやり直します。これまでの履歴は消えます。\n\n"
					L"やり直しますか？「いいえ」の場合は、次にプラグインを有効にしたときに反映されます。", true)) {
				m_Settings = m_Stored.Resolve(m_DefaultDirectory);
				m_Running = m_Stored;
				Restart();
			}
			// On "No", defer all changes (including translation) until the next Enable().
		} else {
			m_Settings = m_Stored.Resolve(m_DefaultDirectory);
			ApplyTranslation();
		}
		return true;
	}

	// The 翻訳 check box of the panel. Saved in the ini like the settings dialog.
	void ToggleTranslation()
	{
		const bool next = !(m_Enabled ? m_Settings.Translation.Enabled : m_Stored.Translation.Enabled);
		m_Stored.Translation.Enabled = next;
		m_Settings.Translation.Enabled = next;
		// A failure (e.g. a read-only Plugins folder) leaves it switched for this session only.
		if (!m_Ini.empty())
			m_Stored.Save(m_Ini);
		ApplyTranslation();
	}

	// Starts or stops the translation as m_Settings says, keeping the history.
	void ApplyTranslation()
	{
		if (m_Panel)
			InvalidateRect(GetDlgItem(m_Panel, Translation), nullptr, FALSE);
		if (!m_Enabled || m_Translating == m_Settings.Translation.Enabled)
			return;
		// Stopping waits for a llama-server that the plugin started to end.
		const auto cursor = SetCursor(LoadCursor(nullptr, IDC_WAIT));
		m_Client.SetTranslation(m_Settings.Translation);
		SetCursor(cursor);
		m_Translating = m_Settings.Translation.Enabled;
		m_MinimumMs = m_Settings.Translation.MinimumMs;
		// Only the captions from now on, in the new style.
		m_Display = {m_Text.Cues.size()};
		m_Caption.clear();
		if (m_Overlay)
			InvalidateRect(m_Overlay, nullptr, FALSE);
	}

	// A message box in TVTest's dialog style (dark mode included). Returns
	// true for はい, or for OK when it is not a question.
	bool ShowMessage(HWND owner, const std::wstring &text, bool question)
	{
		MessageDialog dialog{text, question};
		TVTest::ShowDialogInfo info{};
		info.Size = sizeof(info);
		info.hinst = g_hinstDLL;
		info.pszTemplate = MAKEINTRESOURCEW(IDD_MESSAGE);
		info.pMessageFunc = MessageDialog::Proc;
		info.pClientData = &dialog;
		info.hwndOwner = owner;
		return m_pApp->ShowDialog(&info) == IDOK;
	}

	void Restart()
	{
		m_Client.Stop();
		m_Paused = false;
		m_Text = {};
		m_Display = {};
		m_Caption.clear();
		m_Expires = 0;
		try {
			m_Client.Start(m_Settings);
			m_Translating = m_Settings.Translation.Enabled;
			m_MinimumMs = m_Settings.Translation.MinimumMs;
		} catch (...) {
			m_Translating = false;
			m_MinimumMs = 0;
			m_Text.Status = L"認識を開始できませんでした";
		}
		UpdatePauseCommand();
		RefreshPanel();
	}

	void Disable()
	{
		if (m_Enabled)
			m_pApp->SetAudioCallback(nullptr);
		m_Enabled = false;
		m_Paused = false;
		m_Translating = false;
		m_MinimumMs = 0;
		m_Client.Stop();
		if (m_Overlay)
			DestroyWindow(m_Overlay);
		if (m_Font)
			DeleteObject(m_Font);
		m_Font = nullptr;
		m_FontSize = 0;
		m_Display = {};
		m_Caption.clear();
		m_Expires = 0;
		m_Text = {};
		UpdatePauseCommand();
		RefreshPanel();
	}

	bool Enable()
	{
		m_Settings = m_Stored.Resolve(m_DefaultDirectory);
		m_Running = m_Stored;
		if (m_Panel)
			InvalidateRect(GetDlgItem(m_Panel, Translation), nullptr, FALSE);
		m_Overlay = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT,
			WindowClass, nullptr, WS_POPUP, 0, 0, 0, 0, m_pApp->GetAppWindow(), nullptr, g_hinstDLL, this);
		if (!m_Overlay)
			return false;
		SetLayeredWindowAttributes(m_Overlay, 0, 220, LWA_ALPHA);
		try {
			m_Translating = m_Settings.Translation.Enabled;
			m_MinimumMs = m_Settings.Translation.MinimumMs;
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
		case TVTest::EVENT_PLUGINSETTINGS:
			return self.ShowSettings(reinterpret_cast<HWND>(param));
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
		if (m_PanelFont)
			DeleteObject(m_PanelFont);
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
		control(Translation, L"BUTTON", L"翻訳", BS_OWNERDRAW | WS_TABSTOP);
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

	// Draws the buttons in the panel colors. Overlay and Translation are drawn as check boxes.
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
		const bool checkBox = item.CtlID == Overlay || item.CtlID == Translation;
		if (checkBox) {
			const int size = MulDiv(13, dpi, 96), x = r.left + MulDiv(6, dpi, 96);
			const int y = (r.top + r.bottom - size) / 2;
			RECT box{x, y, x + size, y + size};
			fill(box, Shift(m_PanelBack, sign * (pressed ? 25 : 12)));
			frame(box, border);
			if (item.CtlID == Overlay ? m_Show : (m_Enabled ? m_Settings.Translation.Enabled : m_Stored.Translation.Enabled)) {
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
		if (checkBox) { // Just around the label, like a standard check box.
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
			if (next.Session != m_Text.Session || next.OverlayStart != m_Text.OverlayStart) {
				m_Display = {next.OverlayStart};
				m_Caption.clear();
			}
			if (!m_Translating && (next.Last != m_Text.Last || next.Partial != m_Text.Partial)) {
				m_Caption = next.Last;
				m_Expires = GetTickCount64() + 5000;
				InvalidateRect(m_Overlay, nullptr, FALSE);
			}
			m_Text = std::move(next);
			RefreshPanel();
		}
		const auto now = GetTickCount64();
		if (m_Translating) {
			if (!m_Show || m_Paused) {
				m_Display = {m_Text.Cues.size()};
				m_Caption.clear();
			} else if (m_Display.Advance(m_Text.Cues.size(), now, m_MinimumMs)) {
				m_Caption = m_Text.Cues[m_Display.Next - 1].Text;
				m_Expires = now + 5000;
				InvalidateRect(m_Overlay, nullptr, FALSE);
			}
		}
		if (!m_Show || now >= m_Expires || (m_Caption.empty() && (m_Translating || m_Text.Partial.empty()))) {
			ShowWindow(m_Overlay, SW_HIDE);
			return;
		}
		wchar_t videoClass[128]{};
		if (!IsWindowVisible(m_Video) || !GetClassNameW(m_Video, videoClass, 128)
				|| wcscmp(videoClass, L"TVTest Video Container") != 0) {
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
		const int width = r.right - r.left - margin * 2;
		int captionHeight = size * 3;
		if (m_Translating) {
			// Joined sentences can span several lines, especially with the source above.
			RECT area{0, 0, std::max(1, width - 12), 0};
			if (HDC dc = GetDC(m_Overlay)) {
				auto old = SelectObject(dc, m_Font);
				DrawTextW(dc, m_Caption.c_str(), -1, &area, CaptionFormat | DT_CALCRECT);
				SelectObject(dc, old);
				ReleaseDC(m_Overlay, dc);
				captionHeight = std::min(height * 5 / 6, std::max(captionHeight, int(area.bottom) + 8));
			}
		}
		SetWindowPos(m_Overlay, nullptr, r.left + margin, r.bottom - height / 12 - captionHeight,
			width, captionHeight, SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
	}

	static constexpr UINT CaptionFormat = DT_CENTER | DT_WORDBREAK | DT_NOPREFIX;

	void Paint(HWND hwnd)
	{
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(hwnd, &ps);
		RECT r;
		GetClientRect(hwnd, &r);
		FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
		auto old = SelectObject(dc, m_Font);
		SetBkMode(dc, TRANSPARENT);
		if (m_Translating) {
			RECT area{6, 0, r.right - 6, 0};
			DrawTextW(dc, m_Caption.c_str(), -1, &area, CaptionFormat | DT_CALCRECT);
			area.top = std::max(0L, (r.bottom - area.bottom) / 2);
			area.right = r.right - 6;
			area.bottom = r.bottom;
			SetTextColor(dc, RGB(255, 255, 255));
			DrawTextW(dc, m_Caption.c_str(), -1, &area, CaptionFormat);
			SelectObject(dc, old);
			EndPaint(hwnd, &ps);
			return;
		}
		const int mid = r.bottom / 2;
		auto line = [&](const std::wstring &text, int y, COLORREF color) {
			RECT area{6, y, r.right - 6, y + mid};
			SetTextColor(dc, color);
			DrawTextW(dc, text.c_str(), -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		};
		const int width = std::max(1L, (r.right - 12) / std::max(1, m_FontSize));
		auto safeBoundary = [](const std::wstring &text, size_t pos) {
			if (pos > 0 && pos < text.size()
					&& text[pos - 1] >= 0xD800 && text[pos - 1] <= 0xDBFF
					&& text[pos] >= 0xDC00 && text[pos] <= 0xDFFF)
				++pos;
			return pos;
		};
		auto tail = [width, &safeBoundary](const std::wstring &text) {
			const size_t start = text.size() > size_t(width) ? safeBoundary(text, text.size() - width) : 0;
			return text.substr(start);
		};
		const auto &partial = m_Text.Partial;
		if (partial.empty() && m_Caption.size() > size_t(width)) {
			const size_t split = safeBoundary(m_Caption, m_Caption.size() - width);
			line(tail(m_Caption.substr(0, split)), 0, RGB(255, 255, 255));
			line(m_Caption.substr(split), mid, RGB(255, 255, 255));
		} else {
			line(tail(m_Caption), partial.empty() ? mid / 2 : 0, RGB(255, 255, 255));
			line(tail(partial), mid, RGB(255, 226, 120));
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
				MoveWindow(GetDlgItem(hwnd, Status), 4, 0, std::max(0, w - 8), row, TRUE);
				MoveWindow(GetDlgItem(hwnd, History), 0, row, std::max(0, w), std::max(0, h - 4 * row), TRUE);
				MoveWindow(GetDlgItem(hwnd, Partial), 4, std::max(0, h - 3 * row), std::max(0, w - 8), 2 * row, TRUE);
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
				case Translation:
					if (HIWORD(wp) == BN_CLICKED || HIWORD(wp) == BN_DOUBLECLICKED)
						self->ToggleTranslation();
					break;
				case Pause:
					if (HIWORD(wp) == BN_CLICKED || HIWORD(wp) == BN_DOUBLECLICKED)
						self->TogglePause();
					break;
				case Save:
					if (HIWORD(wp) == BN_CLICKED)
						if (!SaveTranscript(hwnd, self->m_Text))
							self->ShowMessage(hwnd, L"保存できませんでした。", false);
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
