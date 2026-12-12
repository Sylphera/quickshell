#include "main_stall.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <map>
#include <thread>
#include <vector>

#include <qcoreapplication.h>
#include <qdir.h>
#include <qloggingcategory.h>
#include <qstring.h>
#include <qtimer.h>
#include <qt_windows.h>

#include <dbghelp.h>

namespace qs::windows {

namespace {

Q_LOGGING_CATEGORY(logStall, "quickshell.windows.stall", QtInfoMsg);

// The main thread marks this often that it is still turning.
constexpr int BEAT_MS = 20;
// The watcher looks this often, and from this long without a mark calls it a stall.
constexpr int LOOK_MS = 25;
constexpr int STALL_MS = 150;
constexpr int MAX_FRAMES = 64;
// Stacks shown for each stall, and frames of each.
constexpr int SHOWN_STACKS = 3;
constexpr int SHOWN_FRAMES = MAX_FRAMES;

std::atomic<qint64> gBeat {0};

qint64 now() {
	LARGE_INTEGER counter {};
	QueryPerformanceCounter(&counter);
	return counter.QuadPart;
}

double toMs(qint64 ticks) {
	static const auto frequency = [] {
		LARGE_INTEGER value {};
		QueryPerformanceFrequency(&value);
		return static_cast<double>(value.QuadPart);
	}();
	return static_cast<double>(ticks) * 1000.0 / frequency;
}

struct Sample {
	std::array<DWORD64, MAX_FRAMES> pc {};
	int frames = 0;
};

// While the thread is held nothing here may take a lock it could hold: no heap, no loader, no logging. The unwind
// tables of loaded modules are read in place; past a frame without any (JIT code) the walk stops.
int walk(HANDLE thread, Sample& sample) {
	sample.frames = 0;
	if (SuspendThread(thread) == static_cast<DWORD>(-1)) return 0;
	CONTEXT context {};
	context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
	if (GetThreadContext(thread, &context) != FALSE) {
		auto leafTried = false;
		while (sample.frames < MAX_FRAMES && context.Rip != 0) {
			sample.pc[sample.frames++] = context.Rip;
			DWORD64 base = 0;
			auto* function = RtlLookupFunctionEntry(context.Rip, &base, nullptr);
			const auto stack = context.Rsp;
			if (function == nullptr) {
				// A leaf function keeps its return address on top of the stack; once only.
				if (leafTried) break;
				leafTried = true;
				context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
				context.Rsp += 8;
			} else {
				void* handler = nullptr;
				DWORD64 frame = 0;
				RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, function, &context, &handler, &frame, nullptr);
			}
			if (context.Rsp <= stack) break;
		}
	}
	ResumeThread(thread);
	return sample.frames;
}

QString nameOf(DWORD64 pc) {
	auto process = GetCurrentProcess();
	alignas(SYMBOL_INFOW) std::array<char, sizeof(SYMBOL_INFOW) + 512 * sizeof(wchar_t)> buffer {};
	auto* symbol = reinterpret_cast<SYMBOL_INFOW*>(buffer.data());
	symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
	symbol->MaxNameLen = 511;
	IMAGEHLP_MODULEW64 module {};
	module.SizeOfStruct = sizeof(module);
	const auto moduleName = SymGetModuleInfoW64(process, pc, &module) != FALSE ? QString::fromWCharArray(module.ModuleName) : QStringLiteral("?");
	DWORD64 offset = 0;
	if (SymFromAddrW(process, pc, &offset, symbol) == FALSE)
		return QStringLiteral("%1!0x%2").arg(moduleName).arg(pc - module.BaseOfImage, 0, 16);
	auto name = QStringLiteral("%1!%2").arg(moduleName, QString::fromWCharArray(symbol->Name, static_cast<int>(symbol->NameLen)));
	IMAGEHLP_LINEW64 line {};
	line.SizeOfStruct = sizeof(line);
	DWORD column = 0;
	if (SymGetLineFromAddrW64(process, pc, &column, &line) != FALSE)
		name += QStringLiteral(" (%1:%2)").arg(QDir(QString::fromWCharArray(line.FileName)).dirName()).arg(line.LineNumber);
	return name;
}

void report(double heldMs, const std::vector<Sample>& samples) {
	auto process = GetCurrentProcess();
	SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
	const auto path = QCoreApplication::applicationDirPath().toStdWString();
	// Opened for each report and closed after it: held open, the symbol files could not be rebuilt.
	const auto symbols = SymInitializeW(process, path.c_str(), TRUE) != FALSE;
	// The same place seen again and again is where the time went: the stacks grouped by their innermost frames.
	std::map<std::vector<DWORD64>, int> seen;
	std::map<std::vector<DWORD64>, const Sample*> example;
	for (const auto& sample: samples) {
		auto key = std::vector<DWORD64>(sample.pc.begin(), sample.pc.begin() + std::min(sample.frames, 6));
		++seen[key];
		example.try_emplace(key, &sample);
	}
	std::vector<std::pair<int, std::vector<DWORD64>>> order;
	for (const auto& [key, count]: seen) order.emplace_back(count, key);
	std::ranges::sort(order, std::greater {}, &std::pair<int, std::vector<DWORD64>>::first);
	qCInfo(logStall).nospace() << "Main thread held " << qRound(heldMs) << " ms, looked at " << samples.size() << " times";
	for (auto i = 0; i < std::min<int>(SHOWN_STACKS, static_cast<int>(order.size())); ++i) {
		const auto& sample = *example[order[i].second];
		QStringList frames;
		for (auto f = 0; f < std::min(sample.frames, SHOWN_FRAMES); ++f) frames << nameOf(sample.pc[f]);
		qCInfo(logStall).noquote().nospace() << "  " << order[i].first << " of " << samples.size() << ":\n    "
		                                     << frames.join(QStringLiteral("\n    "));
	}
	if (symbols) SymCleanup(process);
}

void watch(HANDLE main) {
	SetThreadDescription(GetCurrentThread(), L"qs stall watch");
	std::vector<Sample> samples;
	qint64 since = 0;
	for (;;) {
		Sleep(LOOK_MS);
		const auto beat = gBeat.load();
		const auto quiet = toMs(now() - beat);
		if (quiet >= STALL_MS) {
			if (since == 0) {
				since = beat;
				samples.clear();
			}
			if (samples.size() < 400) {
				Sample sample;
				if (walk(main, sample) > 0) samples.push_back(sample);
			}
		} else if (since != 0) {
			const auto held = toMs(beat - since);
			if (!samples.empty()) report(held, samples);
			since = 0;
		}
	}
}

} // namespace

void startMainStallWatch() {
	static auto started = false;
	if (started || qEnvironmentVariableIsSet("QS_WINDOWS_STALL_WATCH") && qEnvironmentVariableIntValue("QS_WINDOWS_STALL_WATCH") == 0)
		return;
	started = true;
	HANDLE main = nullptr;
	if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &main,
	                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0)
	    == FALSE)
	{
		qCWarning(logStall) << "No handle to the main thread; stalls go unexplained";
		return;
	}
	gBeat = now();
	auto* beat = new QTimer(QCoreApplication::instance());
	beat->setTimerType(Qt::PreciseTimer);
	beat->setInterval(BEAT_MS);
	QObject::connect(beat, &QTimer::timeout, beat, [] { gBeat = now(); });
	beat->start();
	std::thread(watch, main).detach();
	qCInfo(logStall) << "Watching the main thread for stalls over" << STALL_MS << "ms";
}

} // namespace qs::windows
