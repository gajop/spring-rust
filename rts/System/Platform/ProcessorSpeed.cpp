/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "ProcessorSpeed.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <pdh.h>
#else
#include <cstdio>
#include <string>
#include <vector>
#endif

#include "System/Platform/Threading.h"

namespace {
	using Clock = std::chrono::steady_clock;

#ifdef _WIN32
	class Meter {
	public:
		Meter() {
			if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) {
				query = nullptr;
				return;
			}
			// by its English name whatever the system's language
			if (PdhAddEnglishCounterW(query, L"\\Processor Information(_Total)\\% Processor Performance", 0, &counter) != ERROR_SUCCESS) {
				PdhCloseQuery(query);
				query = nullptr;
			}
		}
		~Meter() {
			if (query != nullptr)
				PdhCloseQuery(query);
		}
		// 0 for the first: the counter tells the time between two looks.
		float Read() {
			PDH_FMT_COUNTERVALUE value = {};
			if (query == nullptr || PdhCollectQueryData(query) != ERROR_SUCCESS)
				return 0.0f;
			if (PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, nullptr, &value) != ERROR_SUCCESS)
				return 0.0f;
			return static_cast<float>(value.doubleValue * 0.01);
		}
	private:
		PDH_HQUERY query = nullptr;
		PDH_HCOUNTER counter = nullptr;
	};
#else
	class Meter {
	public:
		Meter() {
			for (unsigned int cpu = 0, count = std::thread::hardware_concurrency(); cpu < count; ++cpu) {
				const std::string dir = "/sys/devices/system/cpu/cpu" + std::to_string(cpu);
				// in kHz; the firmware's nominal speed is in MHz
				double rated = Number(dir + "/cpufreq/base_frequency");
				if (rated <= 0.0)
					rated = Number(dir + "/acpi_cppc/nominal_freq") * 1000.0;
				if (rated <= 0.0)
					rated = Number(dir + "/cpufreq/cpuinfo_max_freq");
				if (rated > 0.0)
					cores.push_back({dir + "/cpufreq/scaling_cur_freq", rated});
			}
		}
		float Read() const {
			double fastest = 0.0;
			for (const Core& core: cores)
				fastest = std::max(fastest, Number(core.path) / core.rated);
			return static_cast<float>(fastest);
		}
	private:
		struct Core { std::string path; double rated; };
		std::vector<Core> cores;

		static double Number(const std::string& path) {
			double value = 0.0;
			if (FILE* file = std::fopen(path.c_str(), "r"); file != nullptr) {
				if (std::fscanf(file, "%lf", &value) != 1)
					value = 0.0;
				std::fclose(file);
			}
			return value;
		}
	};
#endif

	// Some systems take milliseconds to tell: never on the caller's thread.
	class Sampler {
	public:
		~Sampler() {
			{
				std::lock_guard lock(mutex);
				stop = true;
			}
			wake.notify_one();
			if (thread.joinable())
				thread.join();
		}

		Platform::ProcessorSpeed Ask() {
			std::lock_guard lock(mutex);
			const Clock::time_point now = Clock::now();
			if (!thread.joinable()) {
				thread = std::thread([this] { Run(); });
				wanted = true;
				asked = now;
			} else if (now - asked >= std::chrono::seconds(1)) {
				wanted = true;
				asked = now;
				wake.notify_one();
			}
			if (share <= 0.0f)
				return {};
			return {share, std::chrono::duration<float>(now - measured).count()};
		}
	private:
		void Run() {
			Threading::SetThreadName("processor-speed");
			Meter meter;
			std::unique_lock lock(mutex);
			for (;;) {
				wake.wait(lock, [this] { return wanted || stop; });
				if (stop)
					return;
				wanted = false;
				lock.unlock();
				const float read = meter.Read();
				lock.lock();
				share = read;
				measured = Clock::now();
			}
		}

		std::mutex mutex;
		std::condition_variable wake;
		std::thread thread;
		bool wanted = false;
		bool stop = false;
		float share = 0.0f;
		Clock::time_point asked;
		Clock::time_point measured;
	};
}

Platform::ProcessorSpeed Platform::GetProcessorSpeed()
{
	static Sampler sampler;
	return sampler.Ask();
}
