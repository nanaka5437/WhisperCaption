#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct Transcript {
	struct Cue {
		std::wstring Start, End, Text;
	};
	std::vector<Cue> Cues;
	std::wstring History, Last, Partial, Status;
};

struct RecognizerSettings {
	std::wstring Directory;     // Folder containing whisper.dll and ggml*.dll
	std::wstring Model;         // Full path of the ggml model file
	std::string Language = "ja";
	int Threads = 4;
	bool Gpu = true;
	int StepMs = 1500;          // Interval between inferences
	int LengthMs = 10000;       // Commit the window at this length at the latest
	float SilenceLevel = 0.01f; // RMS below this is treated as silence
};

// Recognition runs on the worker thread with whisper.cpp.
// The audio callback never waits for it.
class Recognizer {
public:
	void Start(const RecognizerSettings &settings);
	void Reset();
	void Stop();
	void Push(const short *data, size_t frames, int channels);
	bool Poll(Transcript &result);

private:
	void Run(RecognizerSettings settings);
	void Recognize(const RecognizerSettings &settings, struct whisper_context *ctx);
	void SetStatus(const std::wstring &status);
	static bool Abort(void *data);

	std::mutex m_Mutex;
	std::condition_variable m_Changed;
	std::thread m_Worker;
	// Written under m_Mutex. Atomic so that the abort callback can read them lock-free.
	std::atomic<bool> m_Stop{true};
	std::atomic<unsigned> m_Generation{0};
	bool m_Dirty = false;
	Transcript m_Result;

	// Ten seconds of mono 48 kHz PCM, so that a slow inference does not lose
	// audio. Drop oldest samples on overflow.
	std::vector<short> m_Buffer = std::vector<short>(48000 * 10);
	size_t m_Head = 0, m_Count = 0;
};
