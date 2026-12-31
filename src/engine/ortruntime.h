#pragma once

// onnx runtime. windows loads the packaged DLL on demand so a missing one
// cannot prevent startup, elsewhere it is linked when the build found it
#ifdef _WIN32
#define ORT_API_MANUAL_INIT
#endif
#include <onnxruntime_cxx_api.h>
#ifdef _WIN32
#include <windows.h>
#include <dxgi.h>
#include <bit>
#endif
#include <stdexcept>

namespace OrtRuntime {

#ifdef _WIN32

using AppendProvider = OrtStatus*(ORT_API_CALL*)(OrtSessionOptions*, int);

inline HMODULE load() {
    // the api table is process-wide and must outlive every ort object
    static const auto module = [] {
        const auto loaded = LoadLibraryExW(L"onnxruntime.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!loaded) throw std::runtime_error("ONNX Runtime DLL unavailable");
        auto base = std::bit_cast<decltype(&OrtGetApiBase)>(GetProcAddress(loaded, "OrtGetApiBase"));
        const OrtApi* api = base ? base()->GetApi(ORT_API_VERSION) : nullptr;
        if (!api) throw std::runtime_error("ONNX Runtime is too old");
        Ort::InitApi(api);
        return loaded;
    }();
    return module;
}

inline AppendProvider directMl() {
    auto append = std::bit_cast<AppendProvider>(GetProcAddress(load(), "OrtSessionOptionsAppendExecutionProvider_DML"));
    if (!append) throw std::runtime_error("DirectML provider unavailable");
    return append;
}

// the hardware adapter with the most memory of its own
inline int gpuIndex() {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))))
        throw std::runtime_error("Cannot enumerate graphics adapters");
    SIZE_T memory = 0;
    int best = -1;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT index = 0; factory->EnumAdapters1(index, &adapter) == S_OK; ++index) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            (best < 0 || desc.DedicatedVideoMemory > memory)) {
            best = static_cast<int>(index);
            memory = desc.DedicatedVideoMemory;
        }
        adapter->Release();
    }
    factory->Release();
    if (best < 0) throw std::runtime_error("No hardware adapter available");
    return best;
}

#else

inline void load() {}

#endif

} // namespace OrtRuntime
