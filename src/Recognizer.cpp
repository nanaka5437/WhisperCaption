#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include "Recognizer.h"
#include "Engine.h"

namespace {
constexpr int SampleRate = Engine::SampleRate; // 16 kHz

// Windowed sinc low-pass filter before decimation by three. Retain state
// across packets so packet boundaries do not introduce discontinuities.
class Decimator {
	static constexpr int Radius = 31;
	double m_Taps[2 * Radius + 1]{};
	short m_History[2 * Radius + 1]{};
	size_t m_Pos = 0;

public:
	Decimator()
	{
		constexpr double pi = 3.141592653589793;
		constexpr double cutoff = 6800.0 / 48000;
		double sum = 0;
		for (int i = -Radius; i <= Radius; ++i) {
			const double sinc = i ? sin(2 * pi * cutoff * i) / (pi * i) : 2 * cutoff;
			sum += m_Taps[i + Radius] = sinc * (0.54 + 0.46 * cos(pi * i / Radius));
		}
		for (auto &tap : m_Taps)
			tap /= sum;
	}

	float Convert(const short *samples)
	{
		for (int i = 0; i < 3; ++i) {
			m_History[m_Pos] = samples[i];
			m_Pos = (m_Pos + 1) % std::size(m_History);
		}
		size_t pos = m_Pos;
		double sum = 0;
		for (double tap : m_Taps) {
			sum += m_History[pos] * tap;
			pos = (pos + 1) % std::size(m_History);
		}
		return static_cast<float>(std::clamp(sum / 32768.0, -1.0, 1.0));
	}
};

// "HH:MM:SS" in local time, of a FILETIME in UTC.
std::wstring FormatClock(unsigned long long time)
{
	FILETIME utc{static_cast<DWORD>(time), static_cast<DWORD>(time >> 32)};
	SYSTEMTIME system, local;
	if (!FileTimeToSystemTime(&utc, &system) || !SystemTimeToTzSpecificLocalTime(nullptr, &system, &local))
		return L"--:--:--";
	wchar_t text[16];
	swprintf_s(text, L"%02u:%02u:%02u", local.wHour, local.wMinute, local.wSecond);
	return text;
}

unsigned long long Now()
{
	FILETIME now;
	GetSystemTimeAsFileTime(&now);
	return (static_cast<unsigned long long>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
}

// "H:MM:SS.mmm", the format SaveTranscript() expects.
std::wstring FormatTime(long long samples)
{
	const long long ms = std::max(0LL, samples) * 1000 / SampleRate;
	wchar_t text[32];
	swprintf_s(text, L"%lld:%02lld:%02lld.%03lld", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
	return text;
}

struct AbortState {
	const std::atomic<bool> *Stop;
	const std::atomic<unsigned> *Generation;
	unsigned Expected;
	const std::atomic<unsigned> *Epoch;
	unsigned ExpectedEpoch;
};
}

Recognizer::~Recognizer()
{
	Stop();
}

void Recognizer::Start(const RecognizerSettings &settings)
{
	Stop();
	{
		// Under the lock: the settings dialog restarts while audio arrives.
		std::lock_guard lock(m_Mutex);
		m_Stop = false;
		m_Result = {};
		m_Result.Status = L"準備中";
		m_Paused = false;
		m_Running = false;
		m_Translating = settings.Translation.Enabled;
		m_TranslatorStop = false;
	}
	Reset();
	try {
		if (settings.Translation.Enabled)
			m_Translator = std::thread(&Recognizer::Translate, this, settings.Translation);
		m_Worker = std::thread(&Recognizer::Run, this, settings);
	} catch (...) {
		Stop();
		throw;
	}
}

void Recognizer::SetTranslation(const TranslationSettings &settings)
{
	if (settings.Enabled == m_Translating)
		return;
	if (!settings.Enabled) {
		StopTranslator();
		return;
	}
	{
		std::lock_guard lock(m_Mutex);
		if (m_Stop)
			return; // Not recognizing: Start() applies the setting.
		m_Translating = true;
		m_TranslatorStop = false;
		// At once, before the thread starts the server.
		if (!settings.Server.empty()) {
			m_TranslationStatus = ServerStarting;
			m_Dirty = true;
		}
	}
	try {
		m_Translator = std::thread(&Recognizer::Translate, this, settings);
	} catch (...) {
		std::lock_guard lock(m_Mutex);
		m_Translating = false;
		while (!m_Pending.empty()) {
			Publish(std::move(m_Pending.front().Cue), m_Pending.front().Epoch);
			m_Pending.pop_front();
		}
	}
}

void Recognizer::StopTranslator()
{
	{
		std::lock_guard lock(m_Mutex);
		// Keep queueing behind the in-flight caption until the translator exits.
		m_TranslatorStop = true;
		m_Queued.notify_one();
	}
	// Also waits for a llama-server it started to end.
	if (m_Translator.joinable())
		m_Translator.join();
	std::lock_guard lock(m_Mutex);
	m_Translating = false;
	while (!m_Pending.empty()) {
		Publish(std::move(m_Pending.front().Cue), m_Pending.front().Epoch);
		m_Pending.pop_front();
	}
	m_TranslationStatus.clear();
	m_Dirty = true;
}

void Recognizer::Reset()
{
	std::lock_guard lock(m_Mutex);
	++m_Generation;
	m_Pending.clear();
	m_TranslationStatus.clear();
	m_Buffer.Clear();
	m_ContentionDropped.store(0, std::memory_order_relaxed);
	m_DroppedRemainder = 0;
	m_Skipped = 0;
	m_PausedAt = GetTickCount64(); // A new session starts now, even while paused.
	auto status = std::move(m_Result.Status);
	m_Result = {};
	m_Result.Status = std::move(status);
	m_Result.Session = m_Generation;
	m_Dirty = true;
	m_Changed.notify_one();
}

void Recognizer::Stop()
{
	{
		std::lock_guard lock(m_Mutex);
		m_Stop = true;
		m_Queued.notify_one();
		m_Changed.notify_one();
	}
	if (m_Translator.joinable())
		m_Translator.join();
	if (m_Worker.joinable())
		m_Worker.join();
	std::lock_guard lock(m_Mutex);
	m_Translating = false;
	m_TranslatorStop = false;
	m_Running = false;
}

void Recognizer::SetPaused(bool paused)
{
	std::lock_guard lock(m_Mutex);
	if (paused == m_Paused)
		return;
	m_Paused = paused;
	if (paused) {
		m_PausedAt = GetTickCount64();
		const long long total48k = m_Buffer.Dropped()
			+ m_ContentionDropped.exchange(0, std::memory_order_relaxed)
			+ static_cast<long long>(m_Buffer.Size()) + m_DroppedRemainder;
		m_Skipped += total48k / 3;
		m_DroppedRemainder = total48k % 3;
	} else {
		m_ContentionDropped.store(0, std::memory_order_relaxed);
		m_Skipped += static_cast<long long>(GetTickCount64() - m_PausedAt) * SampleRate / 1000;
	}
	++m_Epoch;
	m_Buffer.Clear();
	m_Result.Partial.clear();
	// No overlap with the audio after the pause, so nothing repeats. Clearing it
	// also hides the caption while paused.
	m_Result.Last.clear();
	m_Result.OverlayStart = m_Result.Cues.size();
	// Keep a loading or error message.
	if (m_Running)
		m_Result.Status = ActiveStatus();
	m_Dirty = true;
	m_Changed.notify_one();
}

void Recognizer::Push(const short *data, size_t frames, int channels)
{
	// With spatial audio TVTest does not downmix, so 22.2ch arrives as 24 channels.
	if (channels < 1 || channels > 32)
		return;
	std::unique_lock lock(m_Mutex, std::try_to_lock);
	if (!lock) {
		if (!m_Stop.load(std::memory_order_relaxed))
			m_ContentionDropped.fetch_add(static_cast<long long>(frames), std::memory_order_relaxed);
		return;
	}
	if (m_Stop || m_Paused)
		return;
	// Silence in place of the packets that met a held lock keeps the time stamps
	// right without a restart, which would drop the audio not yet committed.
	for (auto missed = m_ContentionDropped.exchange(0, std::memory_order_relaxed); missed > 0; --missed)
		m_Buffer.Push(0);
	for (size_t i = 0; i < frames; ++i) {
		int sum = 0;
		for (int ch = 0; ch < channels; ++ch)
			sum += *data++;
		m_Buffer.Push(static_cast<short>(sum / channels));
	}
	m_PushedAt = Now();
	m_Changed.notify_one();
}

bool Recognizer::Poll(Transcript &result)
{
	std::lock_guard lock(m_Mutex);
	if (!m_Dirty)
		return false;
	result = m_Result;
	if (m_Running && !m_Paused)
		result.Status += m_TranslationStatus;
	m_Dirty = false;
	return true;
}

// Called under m_Mutex. Pending translations may finish during a pause.
void Recognizer::Publish(Transcript::Cue cue, unsigned epoch)
{
	if (epoch == m_Epoch && !m_Paused)
		m_Result.Last = cue.Text;
	m_Result.History += cue.Clock + L"  " + cue.Text + L"\r\n";
	m_Result.Cues.push_back(std::move(cue));
	if (epoch != m_Epoch || m_Paused)
		m_Result.OverlayStart = m_Result.Cues.size();
	m_Dirty = true;
}

void Recognizer::SetStatus(const std::wstring &status)
{
	std::lock_guard lock(m_Mutex);
	m_Result.Status = status;
	m_Dirty = true;
}

bool Recognizer::Abort(void *data)
{
	auto &state = *static_cast<AbortState *>(data);
	return *state.Stop || *state.Generation != state.Expected || *state.Epoch != state.ExpectedEpoch;
}

void Recognizer::Run(RecognizerSettings settings)
{
	std::unique_ptr<Engine> engine;
	try {
		// The model file chooses the engine: *.gguf is speech.cpp's (Parakeet).
		const auto &model = settings.Model;
		const bool speech = model.size() > 5 && !_wcsicmp(model.c_str() + model.size() - 5, L".gguf");
		engine = speech ? CreateSpeechEngine() : CreateWhisperEngine();
		if (!engine)
			SetStatus(L"この WhisperCaption は Parakeet（*.gguf）に対応していません");
		else if (engine->Load(settings, [this](const std::wstring &status) { SetStatus(status); })) {
			{
				std::lock_guard lock(m_Mutex);
				m_Device = engine->Gpu() ? L" (GPU)" : L" (CPU)";
				m_Running = true;
				m_Result.Status = ActiveStatus();
				m_Dirty = true;
			}
			Recognize(settings, *engine);
		}
	} catch (...) {
		{
			std::lock_guard lock(m_Mutex);
			m_Running = false;
		}
		SetStatus(L"認識エラーのため停止しました");
	}
	engine.reset();
	// Stay idle until disabled, keeping the error message visible.
	std::unique_lock lock(m_Mutex);
	m_Changed.wait(lock, [&] { return m_Stop.load(); });
}

void Recognizer::Recognize(const RecognizerSettings &settings, Engine &engine)
{
	const size_t step = engine.Step();

	AbortState abort{&m_Stop, &m_Generation, 0, &m_Epoch, 0};
	Engine::Context context;
	// The translation models for translation alone are told the source language.
	context.Language = settings.Translation.Format != TranslationFormat::Generic;
	context.Abort = Abort;
	context.AbortData = &abort;

	Decimator filter;
	std::vector<short> input;
	std::vector<float> audio;       // 16 kHz mono
	long long position = 0;         // Position after the last sample since the session started
	unsigned long long endTime = 0; // When the last sample arrived
	unsigned generation = ~0u, epoch = 0;

	for (;;) {
		{
			std::unique_lock lock(m_Mutex);
			m_Changed.wait(lock, [&] {
				return m_Stop || m_Generation != generation || m_Epoch != epoch || m_Buffer.Size() >= step * 3;
			});
			if (m_Stop)
				return;
			if (m_Generation != generation || m_Epoch != epoch) {
				// Channel change, reset or clear starts a new session. Pause and
				// resume only drop the audio not yet recognized.
				if (m_Generation != generation)
					position = 0;
				position += m_Skipped;
				m_Skipped = 0;
				generation = m_Generation;
				epoch = m_Epoch;
				filter = Decimator();
				engine.Restart(position);
				continue;
			}
			if (m_Buffer.Dropped()) {
				// A gap breaks both the filter history and the recognition.
				const long long total48k = m_Buffer.Dropped() + m_DroppedRemainder;
				position += total48k / 3;
				m_DroppedRemainder = total48k % 3;
				engine.Restart(position);
				filter = Decimator();
				m_Result.Partial.clear();
				m_Dirty = true;
			}
			m_Buffer.Read(input);
			endTime = m_PushedAt;
		}
		audio.clear();
		for (size_t i = 0; i < input.size(); i += 3)
			audio.push_back(filter.Convert(&input[i]));
		position += static_cast<long long>(audio.size());

		// Read once per call. The panel can switch translation at any time.
		context.Translating = m_Translating;
		abort.Expected = generation;
		abort.ExpectedEpoch = epoch;
		auto output = engine.Process(audio.data(), audio.size(), context);
		if (output.Kind == Engine::Output::Nothing)
			continue;

		std::lock_guard lock(m_Mutex);
		if (output.Kind == Engine::Output::Error) {
			if (!m_Stop) {
				m_Running = false;
				m_Result.Partial.clear();
				m_Result.Status = output.Text.empty() ? L"認識エラーのため停止しました" : std::move(output.Text);
				m_Dirty = true;
			}
			return;
		}
		if (output.Kind == Engine::Output::Silence) {
			if (generation == m_Generation && epoch == m_Epoch && !m_Result.Partial.empty()) {
				m_Result.Partial.clear();
				m_Dirty = true;
			}
			continue;
		}
		if (m_Stop || generation != m_Generation || epoch != m_Epoch)
			continue;
		if (output.Kind == Engine::Output::Final) {
			for (auto &recognized : output.Cues) {
				// Clock: back from when the last sample arrived, so that gaps in
				// the audio before it do not shift it.
				const auto clock = endTime - static_cast<unsigned long long>(
					std::max(0LL, position - recognized.Start)) * (10000000 / SampleRate);
				Transcript::Cue cue{FormatTime(recognized.Start), FormatTime(recognized.End),
					FormatClock(clock), std::move(recognized.Text)};
				if (m_Translating) { // Under the lock, so that the translation thread is running.
					m_Pending.push_back({std::move(cue), epoch, output.Language});
					m_Queued.notify_one();
				} else {
					Publish(std::move(cue), epoch);
				}
			}
			m_Result.Partial.clear();
		} else {
			m_Result.Partial = std::move(output.Text);
		}
		m_Result.Status = ActiveStatus();
		m_Dirty = true;
	}
}
