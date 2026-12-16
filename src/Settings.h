#pragma once

#include <windows.h>
#include <string>
#include "Recognizer.h"

// The settings as stored in WhisperCaption.ini, [Settings] section.
struct PluginSettings {
	TranslationSettings Translation;
	std::wstring Model = L"ggml-large-v3-turbo-q5_0.bin"; // Relative to the folder, or a full path
	std::wstring VadModel = L"silero-vad-309K-v6.2-F32.gguf"; // For a speech.cpp model. As Model
	std::wstring Directory;     // Empty: the WhisperCaption folder next to the plugin
	std::wstring Language = L"ja";
	int Threads = 0;            // 0: automatic
	bool Gpu = true;
	int StepMs = 1500;
	int LengthMs = 10000;
	int SilenceLevel = 100;     // RMS x 10000
	bool Overlay = true;        // Captions shown when TVTest starts

	void Load(const std::wstring &ini);
	bool Save(const std::wstring &ini) const;
	// Paths made absolute, automatic values filled in.
	RecognizerSettings Resolve(const std::wstring &defaultDirectory) const;
	// Whether the recognizer must restart to apply the other settings.
	bool SameRecognition(const PluginSettings &other) const;
};

// Valid ranges. Values outside are clamped when loaded and refused in the dialog.
struct Range { int Min, Max; };
constexpr Range ThreadsRange{1, 64}, StepRange{500, 10000}, LengthRange{2000, 30000}, SilenceRange{0, 10000};

// Writes WhisperCaption.ini with the defaults and a comment for each key,
// unless it exists. UTF-16 with a BOM, so that the profile APIs keep non-ASCII
// paths. A failure (e.g. a read-only Plugins folder) is ignored.
void CreateDefaultIni(const std::wstring &path);
bool IsRelativePath(const std::wstring &path);

// A message box (IDD_MESSAGE), shown with TVTest's MsgShowDialog() so that it
// follows TVTest's dark mode, unlike MessageBox(). A question has はい/いいえ
// and returns IDOK for はい; otherwise there is one OK button.
struct MessageDialog {
	std::wstring Text;
	bool Question = false;
	static INT_PTR CALLBACK Proc(HWND dialog, UINT msg, WPARAM wp, LPARAM lp, void *self);
};

// The settings dialog (IDD_SETTINGS), shown with TVTest's MsgShowDialog().
// Edits Settings, which is valid when the dialog returns IDOK.
struct SettingsDialog {
	PluginSettings Settings;
	std::wstring DefaultDirectory;
	static INT_PTR CALLBACK Proc(HWND dialog, UINT msg, WPARAM wp, LPARAM lp, void *self);
};
