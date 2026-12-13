#pragma once

// Diagnostic sampling profiler for the editor benchmarks (Windows x64 only).
//
// A background thread suspends the UI thread about 1000 times per second,
// walks its stack with the loaded modules' own unwind tables (.pdata), resumes
// it and stores the raw return addresses. Nothing is symbolized in process;
// tests/editor/symbolize_samples.py maps the addresses to functions offline.
//
// It is only used to attribute UI stalls (enable with Z_BENCH_SAMPLE=1); the
// sampling costs a few percent of UI-thread time, so sampled runs are never
// used for the headline measurements.
//
// While the UI thread is suspended the sampler must not allocate or take any
// lock the UI thread might hold, so module and function lookups use tables
// captured before sampling starts, and frames go into a stack buffer.

#include <QElapsedTimer>
#include <QFile>
#include <QString>
#include <QTextStream>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
#define Z_STACK_SAMPLER_AVAILABLE 1
#include <windows.h>
#include <psapi.h>
#endif

class StackSampler {
public:
    ~StackSampler() { stop(); }

    // Call on the thread to sample. `clock` and `topEventStart` are read from
    // the sampler thread; both must outlive the sampler.
    bool start(const QElapsedTimer* clock, const std::atomic<qint64>* topEventStart) {
#ifdef Z_STACK_SAMPLER_AVAILABLE
        if (running.load()) return true;
        clockSource = clock;
        topEvent = topEventStart;
        HANDLE process = GetCurrentProcess();
        if (!DuplicateHandle(process, GetCurrentThread(), process, &thread,
                THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0)) {
            return false;
        }
        ULONG_PTR low = 0;
        ULONG_PTR high = 0;
        GetCurrentThreadStackLimits(&low, &high);
        stackLow = low;
        stackHigh = high;
        loadModules();
        samples.reserve(1 << 16);
        frames.reserve(1 << 21);
        running.store(true);
        worker = std::thread([this] { run(); });
        return true;
#else
        Q_UNUSED(clock);
        Q_UNUSED(topEventStart);
        return false;
#endif
    }

    void stop() {
#ifdef Z_STACK_SAMPLER_AVAILABLE
        if (!running.exchange(false)) return;
        if (worker.joinable()) worker.join();
        if (thread) {
            CloseHandle(thread);
            thread = nullptr;
        }
#endif
    }

    // samples.csv: sample,ns,top_event_start_ns,frames ("module:rva" hex, innermost first)
    // modules.csv: module,base,path
    bool write(const QString& directory) const {
#ifdef Z_STACK_SAMPLER_AVAILABLE
        QFile moduleFile(directory + "/sampler_modules.csv");
        QFile sampleFile(directory + "/sampler_samples.csv");
        if (!moduleFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return false;
        if (!sampleFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return false;
        QTextStream modulesOut(&moduleFile);
        modulesOut << "module,base,path\n";
        for (size_t i = 0; i < modules.size(); ++i) {
            modulesOut << i << "," << QString::number(modules[i].base, 16) << ",\"" << modules[i].path << "\"\n";
        }
        QTextStream samplesOut(&sampleFile);
        samplesOut << "sample,ns,top_event_start_ns,frames\n";
        for (size_t i = 0; i < samples.size(); ++i) {
            const Sample& s = samples[i];
            samplesOut << i << "," << s.ns << "," << s.topEventStart << ",";
            for (int f = 0; f < s.count; ++f) {
                const uint64_t pc = frames[s.first + f];
                const int m = moduleIndexFor(pc);
                if (f) samplesOut << ' ';
                if (m < 0) {
                    samplesOut << "?:" << QString::number(pc, 16);
                } else {
                    samplesOut << m << ":" << QString::number(pc - modules[m].base, 16);
                }
            }
            samplesOut << "\n";
        }
        return true;
#else
        Q_UNUSED(directory);
        return false;
#endif
    }

    size_t sampleCount() const {
#ifdef Z_STACK_SAMPLER_AVAILABLE
        return samples.size();
#else
        return 0;
#endif
    }

private:
#ifdef Z_STACK_SAMPLER_AVAILABLE
    struct Module {
        uintptr_t base = 0;
        uintptr_t end = 0;
        const RUNTIME_FUNCTION* table = nullptr;
        size_t count = 0;
        QString path;
    };
    struct Sample {
        qint64 ns = 0;
        qint64 topEventStart = -1;
        size_t first = 0;
        int count = 0;
    };

    void refreshModules() {
        // Samples are stored as raw addresses and attributed when written, so
        // a module unloaded in between simply shows up as unknown.
        modules.clear();
        loadModules();
    }

    void loadModules() {
        std::vector<HMODULE> handles(2048);
        DWORD needed = 0;
        if (!EnumProcessModules(GetCurrentProcess(), handles.data(),
                static_cast<DWORD>(handles.size() * sizeof(HMODULE)), &needed)) {
            return;
        }
        handles.resize(std::min<size_t>(handles.size(), needed / sizeof(HMODULE)));
        for (HMODULE handle : handles) {
            MODULEINFO info{};
            if (!GetModuleInformation(GetCurrentProcess(), handle, &info, sizeof(info))) continue;
            Module module;
            module.base = reinterpret_cast<uintptr_t>(info.lpBaseOfDll);
            module.end = module.base + info.SizeOfImage;
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module.base);
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module.base + dos->e_lfanew);
            const IMAGE_DATA_DIRECTORY& exceptions =
                nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
            if (exceptions.VirtualAddress != 0 && exceptions.Size != 0) {
                module.table = reinterpret_cast<const RUNTIME_FUNCTION*>(module.base + exceptions.VirtualAddress);
                module.count = exceptions.Size / sizeof(RUNTIME_FUNCTION);
            }
            wchar_t path[MAX_PATH] = {};
            GetModuleFileNameW(handle, path, MAX_PATH);
            module.path = QString::fromWCharArray(path);
            modules.push_back(module);
        }
        std::sort(modules.begin(), modules.end(), [](const Module& a, const Module& b) { return a.base < b.base; });
    }

    int moduleIndexFor(uint64_t pc) const {
        size_t lo = 0;
        size_t hi = modules.size();
        while (lo < hi) {
            const size_t mid = (lo + hi) / 2;
            if (pc < modules[mid].base) {
                hi = mid;
            } else if (pc >= modules[mid].end) {
                lo = mid + 1;
            } else {
                return static_cast<int>(mid);
            }
        }
        return -1;
    }

    static const RUNTIME_FUNCTION* functionFor(const Module& module, uint64_t pc) {
        const DWORD rva = static_cast<DWORD>(pc - module.base);
        size_t lo = 0;
        size_t hi = module.count;
        while (lo < hi) {
            const size_t mid = (lo + hi) / 2;
            const RUNTIME_FUNCTION& f = module.table[mid];
            if (rva < f.BeginAddress) {
                hi = mid;
            } else if (rva >= f.EndAddress) {
                lo = mid + 1;
            } else {
                return &f;
            }
        }
        return nullptr;
    }

    void run() {
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        int sinceRefresh = 0;
        while (running.load()) {
            // Pick up modules loaded since the last refresh (GPU drivers load
            // late). Done while the UI thread runs: enumeration takes the
            // loader lock.
            if (++sinceRefresh >= 500) {
                sinceRefresh = 0;
                refreshModules();
            }
            sampleOnce();
            if (timer) {
                LARGE_INTEGER due;
                due.QuadPart = -10000; // 1 ms, relative
                SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, INFINITE);
            } else {
                Sleep(1);
            }
        }
        if (timer) CloseHandle(timer);
    }

    void sampleOnce() {
        constexpr int kMaxFrames = 128;
        uint64_t stack[kMaxFrames];
        int count = 0;
        qint64 topStart = -1;
        const qint64 now = clockSource->nsecsElapsed();
        if (SuspendThread(thread) == static_cast<DWORD>(-1)) return;
        CONTEXT context{};
        context.ContextFlags = CONTEXT_FULL;
        if (GetThreadContext(thread, &context)) {
            topStart = topEvent ? topEvent->load(std::memory_order_relaxed) : -1;
            while (count < kMaxFrames && context.Rip != 0) {
                stack[count++] = context.Rip;
                if (context.Rsp < stackLow || context.Rsp + 8 > stackHigh) break;
                const int m = moduleIndexFor(context.Rip);
                if (m < 0) break;
                const RUNTIME_FUNCTION* function = functionFor(modules[m], context.Rip);
                if (!function) {
                    // Leaf function without unwind data: return address on top of the stack.
                    context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
                    context.Rsp += 8;
                } else {
                    PVOID handlerData = nullptr;
                    DWORD64 establisherFrame = 0;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, modules[m].base, context.Rip,
                        const_cast<PRUNTIME_FUNCTION>(function), &context, &handlerData, &establisherFrame, nullptr);
                }
            }
        }
        ResumeThread(thread);
        Sample sample;
        sample.ns = now;
        sample.topEventStart = topStart;
        sample.first = frames.size();
        sample.count = count;
        frames.insert(frames.end(), stack, stack + count);
        samples.push_back(sample);
    }

    const QElapsedTimer* clockSource = nullptr;
    const std::atomic<qint64>* topEvent = nullptr;
    HANDLE thread = nullptr;
    uintptr_t stackLow = 0;
    uintptr_t stackHigh = 0;
    std::vector<Module> modules;
    std::vector<Sample> samples;
    std::vector<uint64_t> frames;
    std::thread worker;
#endif
    std::atomic<bool> running{false};
};
