#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <cmath>
#include "Engine.h"
#include "Recognizer.h"
#include "CaptionTiming.h"
#include "SpeechCheck.h"
#include "Text.h"
#include "whisper.h"
#include "ggml-backend.h"

namespace {
static_assert(WHISPER_SAMPLE_RATE == Engine::SampleRate);
constexpr int SampleRate = Engine::SampleRate;
constexpr size_t KeepSamples = SampleRate / 5;  // Overlap kept between windows (200 ms)
constexpr size_t TailSamples = SampleRate * 7 / 10; // Trailing silence that ends an utterance

// Measured with large-v3-turbo on Japanese speech with recorded pauses. Average
// log probability of the tokens: about -0.1 for speech, -0.5 for made-up text.
constexpr float PauseVoice = 0.1f;     // Fewer seconds of voice in a window are a pause.
constexpr float VoiceFloor = 0.0015f;  // The voice may be this quiet (RMS) where it fades out.
constexpr float PauseLogProb = -0.2f;  // Text in a pause has to be this sure.
constexpr size_t MissedTokens = 10;    // When text this long shrinks to less than half as the
constexpr float MissedLogProb = -0.1f; // window grows, and is less sure than this, it is wrong.

float Rms(const float *begin, const float *end)
{
	if (begin == end)
		return 0;
	double sum = 0;
	for (auto p = begin; p != end; ++p)
		sum += double(*p) * *p;
	return static_cast<float>(std::sqrt(sum / (end - begin)));
}

void Log(ggml_log_level level, const char *text, void *)
{
	if (level >= GGML_LOG_LEVEL_WARN)
		OutputDebugStringA(text);
}

// Ends a repetition loop while decoding: the token that would start the next
// round is not allowed, and Whisper goes on with the speech or stops. Without
// this it repeats the words until the token limit and loses what follows.
void EndLoop(whisper_context *, whisper_state *, const whisper_token_data *tokens, int count,
	float *logits, void *)
{
	constexpr int longest = static_cast<int>(SpeechCheck::LoopUnit * SpeechCheck::LoopTimes);
	std::vector<int> ids;
	for (int i = std::max(0, count - longest); i < count; ++i)
		ids.push_back(tokens[i].id);
	if (const size_t unit = SpeechCheck::LoopAtEnd(ids))
		logits[ids[ids.size() - unit]] = -INFINITY;
}

// Loads whisper.dll, ggml.dll and the ggml backends from the plugin's folder.
// The backends (ggml-cpu-*.dll, ggml-cuda.dll, ...) are loaded at run time, so
// a GPU backend whose runtime is missing is just skipped and the CPU is used.
// ggml-cuda.dll needs cudart/cublas, found in the folder itself or in the CUDA
// Toolkit (CUDA_PATH, CUDA_PATH_Vxx_y). ggml loads the backends with plain
// LoadLibraryW, which does not search those folders, so load them here first
// while the folders are added; ggml then gets the modules already loaded.
bool LoadWhisper(const std::wstring &directory)
{
	struct DllDirGuard {
		std::vector<DLL_DIRECTORY_COOKIE> Cookies;
		~DllDirGuard()
		{
			for (auto cookie : Cookies)
				RemoveDllDirectory(cookie);
		}
	} dirs;
	struct ErrorModeGuard {
		DWORD Old = 0;
		BOOL Restored = FALSE;
		explicit ErrorModeGuard(DWORD mode) { Restored = SetThreadErrorMode(mode, &Old); }
		~ErrorModeGuard()
		{
			if (Restored)
				SetThreadErrorMode(Old, nullptr);
		}
	};
	auto add = [&](std::wstring dir) {
		for (auto sub : {L"\\bin", L"\\bin\\x64"}) {
			const auto bin = dir + sub;
			const DWORD attributes = GetFileAttributesW(bin.c_str());
			if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY))
				continue;
			if (auto cookie = AddDllDirectory(bin.c_str()))
				dirs.Cookies.push_back(cookie);
		}
	};
	if (auto env = GetEnvironmentStringsW()) {
		for (auto p = env; *p; p += wcslen(p) + 1) {
			const std::wstring entry(p);
			const auto eq = entry.find(L'=');
			if (eq != std::wstring::npos && eq >= 9 && _wcsnicmp(entry.c_str(), L"CUDA_PATH", 9) == 0)
				add(entry.substr(eq + 1));
		}
		FreeEnvironmentStringsW(env);
	}
	constexpr DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
	ErrorModeGuard errorMode(SEM_FAILCRITICALERRORS); // No dialog for a missing CUDA DLL
	bool ok = LoadLibraryExW((directory + L"\\whisper.dll").c_str(), nullptr, flags) != nullptr;
	WIN32_FIND_DATAW found;
	HANDLE find = ok ? FindFirstFileW((directory + L"\\ggml-*.dll").c_str(), &found) : INVALID_HANDLE_VALUE;
	if (find != INVALID_HANDLE_VALUE) {
		do {
			const std::wstring name(found.cFileName);
			if (_wcsicmp(name.c_str(), L"ggml-base.dll") != 0) // Loaded with whisper.dll
				LoadLibraryExW((directory + L"\\" + name).c_str(), nullptr, flags); // A failure is skipped.
		} while (FindNextFileW(find, &found));
		FindClose(find);
	}
	for (auto cookie : dirs.Cookies)
		RemoveDllDirectory(cookie);
	dirs.Cookies.clear();
	if (ok) {
		ggml_backend_load_all_from_path(Narrow(directory).c_str()); // UTF-8
		ok = ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_CPU) != nullptr;
	}
	return ok;
}

// Recognizes a window that grows by Step() samples: the text so far is the
// partial text, and the window is committed at a pause in speech or when it
// reaches LengthMs. Its last 200 ms start the next window, so the first caption
// of a window may repeat the last one, and is then dropped. Text that Whisper
// made up is dropped, and loops are said once.
class WhisperEngine final : public Engine {
public:
	~WhisperEngine() override
	{
		if (m_Context)
			whisper_free(m_Context);
	}

	bool Load(const RecognizerSettings &settings, const std::function<void(const std::wstring &)> &status) override
	{
		m_Settings = settings;
		// speech.cpp's ggml.dll and whisper.cpp's have the same names: a process
		// can hold only one of them.
		if (GetModuleHandleW(L"speech.dll")) {
			status(L"whisper のモデルに切り替えるには TVTest を再起動してください（Parakeet を読み込み済み）");
			return false;
		}
		// whisper.dll and ggml.dll are delay-loaded. Load them from the plugin's
		// own folder so that their dependencies resolve there too.
		if (!LoadWhisper(settings.Directory)) {
			status(L"whisper.dll を読み込めません: " + settings.Directory + L"\\whisper.dll");
			return false;
		}
		if (GetFileAttributesW(settings.Model.c_str()) == INVALID_FILE_ATTRIBUTES) {
			status(L"モデルがありません: " + settings.Model);
			return false;
		}
		// whisper.cpp only logs an unknown code, and then recognizes with a wrong prompt.
		const auto &language = m_Settings.Language;
		if (!language.empty() && language != "auto" && whisper_lang_id(language.c_str()) < 0) {
			status(L"言語コードが正しくありません: " + Widen(language.c_str()) + L"（日本語は ja、英語は en、自動判定は auto）");
			return false;
		}
		status(L"モデル読み込み中");
		whisper_log_set(Log, nullptr);
		auto params = whisper_context_default_params();
		params.use_gpu = settings.Gpu;
		m_Context = whisper_init_from_file_with_params(Narrow(settings.Model).c_str(), params);
		if (!m_Context) {
			status(L"モデルを読み込めません: " + settings.Model);
			return false;
		}
		// whisper.cpp uses the first GPU when asked to and one is available.
		m_Gpu = settings.Gpu && (ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_GPU)
			|| ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_IGPU));

		m_Step = size_t(std::max(500, settings.StepMs)) * SampleRate / 1000;
		m_Length = std::max(m_Step * 2, size_t(std::max(2000, settings.LengthMs)) * SampleRate / 1000);

		m_Params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
		m_Params.n_threads = std::max(1, settings.Threads);
		m_Params.language = m_Settings.Language.c_str();
		m_Params.translate = false;
		m_Params.no_context = true;       // Conditioning on earlier text tends to loop.
		m_Params.print_progress = false;
		m_Params.print_realtime = false;
		m_Params.print_special = false;
		m_Params.print_timestamps = false;
		m_Params.suppress_blank = true;
		m_Params.suppress_nst = true;     // No "(音楽)" style non-speech tokens
		m_Params.temperature_inc = 0.0f;  // No fallback decoding. Faster, fewer hallucinations.
		m_Params.no_speech_thold = 0.6f;
		m_Params.logits_filter_callback = EndLoop;
		return true;
	}

	bool Gpu() const override { return m_Gpu; }
	size_t Step() const override { return m_Step; }

	void Restart(long long position) override
	{
		m_Window.clear();
		m_Kept = 0;
		m_Heard = {};
		m_Start = position;
		m_Last.clear();
	}

	Output Process(const float *audio, size_t count, const Context &context) override
	{
		m_Window.insert(m_Window.end(), audio, audio + count);
		Output output;

		// Skip inference when the window is empty or silent.
		if (m_Window.empty()) {
			output.Kind = Output::Silence;
			return output;
		}
		const float level = Rms(m_Window.data(), m_Window.data() + m_Window.size());
		if (level < m_Settings.SilenceLevel) {
			KeepTail(KeepSamples);
			m_Last.clear(); // The old overlap was replaced by silence.
			output.Kind = Output::Silence;
			return output;
		}

		// Commit at a pause in speech or when the window gets too long.
		const auto quiet = [&](size_t samples) {
			return m_Window.size() > samples && Rms(m_Window.data() + m_Window.size() - samples,
				m_Window.data() + m_Window.size()) < std::max(m_Settings.SilenceLevel, level * 0.35f);
		};
		const bool translating = context.Translating;
		// At short intervals, allow one more inference when a hard cut would
		// leave a fraction of a spoken word in the next window.
		const bool grace = translating && m_Step <= SampleRate
			&& m_Window.size() < m_Length + m_Step && !quiet(TailSamples);
		const bool limit = m_Window.size() >= m_Length && !grace;
		// With frequent inference a short pause inside a sentence can land
		// exactly on the end of a window. Give it a little more context.
		const size_t pause = translating && m_Step < SampleRate ? SampleRate * 95 / 100 : TailSamples;
		bool commit = limit || (m_Window.size() >= m_Step * 2 && quiet(pause));

		m_Params.abort_callback = context.Abort;
		m_Params.abort_callback_user_data = context.AbortData;
		if (whisper_full(m_Context, m_Params, m_Window.data(), static_cast<int>(m_Window.size())) != 0) {
			// Aborted by Stop() or Reset(): the loop starts over. Otherwise drop
			// this window so that a failure does not let it grow without limit.
			if (!context.Aborted())
				KeepTail(KeepSamples);
			return output;
		}

		auto heard = Read(SpeechCheck::VoicedSeconds(m_Window.data() + m_Kept, m_Window.size() - m_Kept,
			std::min(VoiceFloor, m_Settings.SilenceLevel / 2), PauseVoice) >= PauseVoice, translating);
		// Sometimes a stock phrase replaces the speech of a whole window. Then use
		// the text from before it grew, and leave the newer audio to the next window.
		if (Missed(heard)) {
			heard = m_Heard;
		} else {
			heard.Samples = m_Window.size();
			m_Heard = heard;
		}
		auto &cues = heard.Cues;

		if (translating && commit && !limit && !cues.empty()
				&& !CaptionTiming::SentenceEnd(cues.back().Text) && !quiet(SampleRate * 11 / 10))
			commit = false;

		if (!commit) {
			output.Kind = Output::Partial;
			output.Text = std::move(heard.Text);
			return output;
		}

		// Use the language of this window, including when Language=auto.
		if (context.Language) {
			if (const auto code = whisper_lang_str(whisper_full_lang_id(m_Context)))
				output.Language = Widen(code);
		}
		auto previous = std::move(m_Last);
		m_Last.clear();
		for (auto &cue : cues) {
			if (CaptionTiming::Replayed(previous, cue.Text, &cue == &cues.front(), heard.FirstOffset, KeepSamples))
				continue;
			m_Last = cue.Text;
			output.Cues.push_back(std::move(cue));
		}
		output.Kind = Output::Final;
		KeepTail(m_Window.size() - heard.Samples + KeepSamples);
		return output;
	}

private:
	struct Heard {
		std::vector<Cue> Cues;
		std::wstring Text;
		long long FirstOffset = 0; // Start of the first cue in the window
		size_t Samples = 0;        // Length of the window it was heard in
		size_t Tokens = 0;         // Without loops
		float LogProb = 0;         // Average of the tokens
	};

	// What whisper_full() recognized in the window. Without speech, text is
	// kept only when Whisper is sure of it: whispering has no voice either.
	Heard Read(bool speech, bool translating) const
	{
		Heard heard;
		auto &cues = heard.Cues;
		auto &text = heard.Text;
		double total = 0;
		size_t count = 0;
		const int segments = whisper_full_n_segments(m_Context);
		for (int i = 0; i < segments; ++i) {
			if (whisper_full_get_segment_no_speech_prob(m_Context, i) > m_Params.no_speech_thold)
				continue;
			const char *raw = whisper_full_get_segment_text(m_Context, i);
			if (!raw)
				continue;
			std::vector<int> tokens;
			double sum = 0;
			for (int k = 0; k < whisper_full_n_tokens(m_Context, i); ++k) {
				const auto token = whisper_full_get_token_data(m_Context, i, k);
				if (token.id >= whisper_token_eot(m_Context))
					continue; // Timestamps and other special tokens
				tokens.push_back(token.id);
				sum += token.plog;
			}
			if (!speech && sum < PauseLogProb * tokens.size())
				continue;
			std::string once;
			const auto keep = SpeechCheck::WithoutLoops(tokens);
			if (keep.size() < tokens.size()) {
				for (size_t k : keep)
					once += whisper_token_to_str(m_Context, tokens[k]);
				raw = once.c_str();
			}
			auto segment = Trim(Widen(raw));
			if (segment.empty())
				continue;
			heard.Tokens += keep.size();
			count += tokens.size();
			total += sum;
			// Timestamps are in 10 ms units.
			const long long t0 = std::max(0LL, m_Start + whisper_full_get_segment_t0(m_Context, i) * SampleRate / 100);
			if (cues.empty())
				heard.FirstOffset = t0 - m_Start;
			const long long t1 = std::max(t0, m_Start + whisper_full_get_segment_t1(m_Context, i) * SampleRate / 100);
			if (!text.empty() && text.back() < 128 && segment.front() < 128)
				text += L' ';
			text += segment;
			// A Whisper segment may end mid-sentence. Translate the whole phrase
			// with the first start time and the final end time.
			if (translating && !cues.empty() && !CaptionTiming::SentenceEnd(cues.back().Text)) {
				auto &previous = cues.back();
				if (previous.Text.back() < 128 && segment.front() < 128)
					previous.Text += L' ';
				previous.Text += segment;
				previous.End = std::max({previous.End, t0, t1});
				continue;
			}
			cues.push_back({t0, t1, std::move(segment)});
		}
		if (count)
			heard.LogProb = static_cast<float>(total / count);
		return heard;
	}

	// Whether the speech in m_Heard is gone from what was heard after the window grew.
	bool Missed(const Heard &heard) const
	{
		return m_Heard.Tokens >= MissedTokens && heard.Tokens * 2 < m_Heard.Tokens
			&& (!heard.Tokens || heard.LogProb < MissedLogProb);
	}

	// Drops all but the last keep samples of the window.
	void KeepTail(size_t keep)
	{
		if (m_Window.size() > keep) {
			m_Start += static_cast<long long>(m_Window.size() - keep);
			m_Window.erase(m_Window.begin(), m_Window.end() - keep);
		}
		m_Kept = std::min(m_Window.size(), KeepSamples);
		m_Heard = {};
	}

	RecognizerSettings m_Settings; // m_Params.language points into it.
	whisper_context *m_Context = nullptr;
	whisper_full_params m_Params{};
	bool m_Gpu = false;
	size_t m_Step = 0, m_Length = 0;
	std::vector<float> m_Window; // 16 kHz mono, the audio being recognized
	size_t m_Kept = 0;           // Samples at its start that the last window had too
	Heard m_Heard;               // The last good text of the window as it grew
	long long m_Start = 0;       // Position of m_Window[0] since the session started
	std::wstring m_Last;         // The last caption committed, which the next window may repeat
};
}

std::unique_ptr<Engine> CreateWhisperEngine()
{
	return std::make_unique<WhisperEngine>();
}
