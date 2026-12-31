#include "engine/depthmodel.h"

#if defined(Z_DIRECTML) || defined(Z_ONNXRUNTIME)
#define Z_DEPTH_ORT 1
#include "engine/ortruntime.h"
#endif

#include <QFile>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <thread>

namespace {

constexpr int kPatch = 14;
// depth anything 3 comes as one file with these built in, and answers anything else with a single number
constexpr int kSquares[] = {252, 364, 518, 728, 1036};

// ieee half, for models stored at half precision
uint16_t toHalf(float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, 4);
    const uint32_t sign = (bits >> 16) & 0x8000;
    const int exponent = int((bits >> 23) & 0xff) - 112;
    if (exponent <= 0) return uint16_t(sign);
    if (exponent >= 31) return uint16_t(sign | 0x7c00);
    return uint16_t(sign | uint32_t(exponent) << 10 | (bits & 0x7fffff) >> 13);
}

float fromHalf(uint16_t half) {
    const int exponent = (half >> 10) & 31;
    const float mantissa = float(half & 1023) / 1024.0f;
    const float value = exponent == 0 ? std::ldexp(mantissa, -14) : exponent == 31 ? 65504.0f : std::ldexp(1.0f + mantissa, exponent - 15);
    return half & 0x8000 ? -value : value;
}

// averages when shrinking, so fine texture doesnt turn into depth noise.
// frames are stored bottom row first and the network wants the top one
void prepare(const DecodedVideoFrame& f, int width, int height, std::vector<float>& narrow, std::vector<float>& tensor) {
    constexpr float mean[3] = {0.485f, 0.456f, 0.406f}, deviation[3] = {0.229f, 0.224f, 0.225f};
    struct Tap {
        int first;
        std::vector<float> weights;
    };
    const auto taps = [](int from, int to) {
        std::vector<Tap> out(static_cast<size_t>(to));
        const double scale = double(from) / to, reach = std::max(1.0, scale);
        for (int i = 0; i < to; ++i) {
            const double centre = (i + 0.5) * scale - 0.5;
            Tap& tap = out[size_t(i)];
            tap.first = int(std::ceil(centre - reach));
            const int last = int(std::floor(centre + reach));
            double sum = 0;
            for (int k = tap.first; k <= last; ++k) sum += std::max(0.0, 1.0 - std::abs(k - centre) / reach);
            for (int k = tap.first; k <= last; ++k) tap.weights.push_back(float(std::max(0.0, 1.0 - std::abs(k - centre) / reach) / sum));
        }
        return out;
    };
    const auto across = taps(f.width, width), down = taps(f.height, height);
    const auto parallel = [](int count, const std::function<void(int, int)>& work) {
        const int workers = std::clamp(int(std::thread::hardware_concurrency()) / 2, 1, 8);
        std::vector<std::thread> threads;
        for (int t = 1; t < workers; ++t) threads.emplace_back(work, count * t / workers, count * (t + 1) / workers);
        work(0, count / workers);
        for (auto& t : threads) t.join();
    };
    narrow.resize(size_t(width) * f.height * 3);
    parallel(f.height, [&](int from, int to) {
        for (int y = from; y < to; ++y) {
            const uint8_t* row = f.rgbData.data() + size_t(f.height - 1 - y) * f.width * 3;
            float* out = narrow.data() + size_t(y) * width * 3;
            for (int x = 0; x < width; ++x) {
                const Tap& tap = across[size_t(x)];
                float sum[3] = {};
                for (size_t k = 0; k < tap.weights.size(); ++k) {
                    const uint8_t* p = row + std::clamp(tap.first + int(k), 0, f.width - 1) * 3;
                    for (int c = 0; c < 3; ++c) sum[c] += p[c] * tap.weights[k];
                }
                for (int c = 0; c < 3; ++c) out[x * 3 + c] = sum[c] / 255.0f;
            }
        }
    });
    tensor.resize(size_t(width) * height * 3);
    parallel(height, [&](int from, int to) {
        std::vector<float> sum(size_t(width) * 3);
        for (int y = from; y < to; ++y) {
            std::fill(sum.begin(), sum.end(), 0.0f);
            const Tap& tap = down[size_t(y)];
            for (size_t k = 0; k < tap.weights.size(); ++k) {
                const float* row = narrow.data() + size_t(std::clamp(tap.first + int(k), 0, f.height - 1)) * width * 3;
                for (size_t i = 0; i < sum.size(); ++i) sum[i] += row[i] * tap.weights[k];
            }
            for (int x = 0; x < width; ++x) for (int c = 0; c < 3; ++c) {
                tensor[size_t(c) * width * height + size_t(y) * width + x] = (sum[size_t(x) * 3 + c] - mean[c]) / deviation[c];
            }
        }
    });
}

} // namespace

struct DepthModel::Impl {
#ifdef Z_DEPTH_ORT
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> session;
    std::string inputName, outputName;
    bool half = false;
    std::vector<uint16_t> halves;
#endif
    std::vector<float> narrow, tensor;
    int fixedWidth = 0, fixedHeight = 0; // models exported at one size
#ifdef Z_DEPTH_ORT
    std::filesystem::path file;
    std::string heightName, widthName;
    bool gpu = false, squares = false;
    int builtWidth = 0, builtHeight = 0;

    // a graph with open sizes cant be compiled for the card and runs many times slower.
    // the ones with squares are fixed inside, and onnx runtime 1.24 breaks them when told the size
    void build(int width, int height) {
        if (session && (!gpu || squares || (width == builtWidth && height == builtHeight))) return;
        session.reset();
        Ort::SessionOptions options;
        if (gpu) {
#ifdef _WIN32
            options.DisableMemPattern().SetExecutionMode(ORT_SEQUENTIAL).SetIntraOpNumThreads(1);
            Ort::ThrowOnError(OrtRuntime::directMl()(options, OrtRuntime::gpuIndex()));
#else
            OrtCUDAProviderOptions cuda{};
            options.AppendExecutionProvider_CUDA(cuda);
#endif
            if (width > 0) {
                options.AddFreeDimensionOverrideByName("batch_size", 1);
                if (!heightName.empty()) options.AddFreeDimensionOverrideByName(heightName.c_str(), height);
                if (!widthName.empty()) options.AddFreeDimensionOverrideByName(widthName.c_str(), width);
            }
        } else {
            // leave the editor some cores
            options.SetIntraOpNumThreads(std::clamp(int(std::thread::hardware_concurrency()) / 2, 1, 16));
        }
        session = std::make_unique<Ort::Session>(*env, file.c_str(), options);
        builtWidth = width;
        builtHeight = height;
    }

    Ort::Value run(std::vector<float>& pixels, int width, int height) {
        const std::array<int64_t, 4> dims{1, 3, height, width};
        const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value input{nullptr};
        if (half) {
            halves.resize(pixels.size());
            std::transform(pixels.begin(), pixels.end(), halves.begin(), toHalf);
            input = Ort::Value::CreateTensor(memory, static_cast<void*>(halves.data()), halves.size() * 2, dims.data(), dims.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16);
        } else {
            input = Ort::Value::CreateTensor<float>(memory, pixels.data(), pixels.size(), dims.data(), dims.size());
        }
        const char* in = inputName.c_str();
        const char* name = outputName.c_str();
        auto results = session->Run(Ort::RunOptions{nullptr}, &in, &input, 1, &name, 1);
        return std::move(results.front());
    }

    bool onlySquares() {
        try {
            std::vector<float> tiny(size_t(3) * 56 * 56);
            return run(tiny, 56, 56).GetTensorTypeAndShapeInfo().GetElementCount() == 1;
        } catch (const std::exception&) {
            return false;
        }
    }
#endif
};

DepthModel::DepthModel() = default;
DepthModel::~DepthModel() = default;

QStringList DepthModel::backends() {
#if defined(Z_DIRECTML)
    return {"Automatic", "GPU (DirectML)", "CPU"};
#elif defined(Z_DEPTH_ORT)
    const auto have = Ort::GetAvailableProviders();
    const bool cuda = std::find(have.begin(), have.end(), "CUDAExecutionProvider") != have.end();
    return {"Automatic", cuda ? "GPU (CUDA)" : "GPU (not in this build)", "CPU"};
#else
    return {};
#endif
}

bool DepthModel::load(const QString& path, Backend backend, QString* error) {
    impl.reset();
    where.clear();
    const auto fail = [&](const QString& why) {
        impl.reset();
        if (error) *error = why;
        return false;
    };
    if (!QFile::exists(path)) return fail("The depth model is not installed.");
    QString trouble;
#ifdef Z_DEPTH_ORT
    for (const bool gpu : {true, false}) {
        if ((gpu && backend == Backend::Cpu) || (!gpu && backend == Backend::Gpu)) continue;
        try {
            auto made = std::make_unique<Impl>();
            OrtRuntime::load();
            made->env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_ERROR, "Z depth");
#ifdef _WIN32
            const QString device = gpu ? "DirectML" : "CPU";
#else
            const QString device = gpu ? "CUDA" : "CPU";
#endif
            const auto native = path.toStdU32String();
            made->file = std::filesystem::path(native.begin(), native.end());
            made->gpu = gpu;
            made->build(0, 0);
            if (made->session->GetInputCount() != 1 || made->session->GetOutputCount() < 1) return fail("This model does not take one picture and return one depth map.");
            Ort::AllocatorWithDefaultOptions allocator;
            made->inputName = made->session->GetInputNameAllocated(0, allocator).get();
            made->outputName = made->session->GetOutputNameAllocated(0, allocator).get();
            const auto type = made->session->GetInputTypeInfo(0);
            const auto info = type.GetTensorTypeAndShapeInfo();
            const auto shape = info.GetShape();
            if (shape.size() != 4 || (shape[1] > 0 && shape[1] != 3)) return fail("This model does not take a color picture.");
            made->half = info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16;
            const auto names = info.GetSymbolicDimensions();
            if (names.size() == 4 && names[2] && names[3]) {
                made->heightName = names[2];
                made->widthName = names[3];
            }
            if (shape[2] > 0) made->fixedHeight = int(shape[2]);
            if (shape[3] > 0) made->fixedWidth = int(shape[3]);
            if (!made->fixedWidth && !made->fixedHeight) made->squares = made->onlySquares();
            impl = std::move(made);
            where = device;
            return true;
        } catch (const std::exception& e) {
            trouble = QString::fromUtf8(e.what());
        }
    }
#endif
    if (trouble.isEmpty()) return fail("This build of Z has no way to run depth models.");
    return fail("The depth model could not be started: " + trouble.simplified().left(240));
}

bool DepthModel::infer(const DecodedVideoFrame& frame, int detail, Raw& out, QString* error) {
    const auto fail = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    if (!impl) return fail("No depth model is loaded.");
    if (frame.width < 2 || frame.height < 2 || frame.rgbData.size() < size_t(frame.width) * frame.height * 3) return fail("The frame is empty.");
    const double scale = double(detail) / std::min(frame.width, frame.height);
    const auto patches = [](double size) { return std::clamp(int(std::lround(size / kPatch)), 4, 148) * kPatch; };
    int width = impl->fixedWidth ? impl->fixedWidth : patches(frame.width * scale);
    int height = impl->fixedHeight ? impl->fixedHeight : patches(frame.height * scale);
#ifdef Z_DEPTH_ORT
    if (impl->squares) {
        // about as many pixels as the picture would have had
        const double side = std::sqrt(double(width) * height);
        width = height = *std::min_element(std::begin(kSquares), std::end(kSquares), [&](int a, int b) { return std::abs(a - side) < std::abs(b - side); });
    }
#endif
    std::vector<float>& tensor = impl->tensor;
    prepare(frame, width, height, impl->narrow, tensor);
    try {
#ifdef Z_DEPTH_ORT
        if (impl->env) {
            impl->build(width, height);
            const Ort::Value result = impl->run(tensor, width, height);
            const auto info = result.GetTensorTypeAndShapeInfo();
            const auto shape = info.GetShape();
            if (shape.size() < 2) return fail("The model returned something that is not a depth map.");
            out.height = int(shape[shape.size() - 2]);
            out.width = int(shape.back());
            const size_t count = size_t(out.width) * out.height;
            if (out.width < 2 || out.height < 2 || info.GetElementCount() != count) return fail("The model returned something that is not a depth map.");
            out.values.resize(count);
            if (info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
                const auto* from = static_cast<const uint16_t*>(result.GetTensorRawData());
                std::transform(from, from + count, out.values.begin(), fromHalf);
            } else if (info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
                std::copy_n(result.GetTensorData<float>(), count, out.values.begin());
            } else {
                return fail("The model returned an unknown number format.");
            }
            return true;
        }
#endif
    } catch (const std::exception& e) {
        return fail("Depth failed on this frame: " + QString::fromUtf8(e.what()).simplified().left(240));
    }
    return fail("No depth model is loaded.");
}
