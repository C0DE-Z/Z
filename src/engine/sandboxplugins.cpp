#include "engine/sandboxplugins.h"

#ifndef Z_SANDBOX_PLUGINS

namespace SandboxPlugins {

bool available() { return false; }

bool describe(const std::string&, std::string&, std::string& error) {
    error = "this build of Z has no WebAssembly runtime";
    return false;
}

bool process(const std::string&, const std::string&, const Frame&, const std::vector<float>&, double, int,
             std::string*) {
    return false;
}

std::string failure(const std::string&) { return {}; }
void unloadAll() {}
void shutdown() {}

} // namespace SandboxPlugins

#else

#include <QDebug>
#include <QFile>
#include <QFileInfo>

#include <wasmtime.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace SandboxPlugins {
namespace {

constexpr uint64_t kMemoryLimit = 512ull << 20;
constexpr qint64 kModuleSizeLimit = 64ll << 20;
constexpr size_t kHeaderLimit = 64 * 1024;
constexpr size_t kLogLimit = 64 * 1024;
constexpr int kSetupBudgetMs = 2000;
constexpr int kTickMs = 5;
constexpr size_t kInstancesPerModule = 6;

std::string firstLine(const std::string& text) {
    return text.substr(0, text.find('\n'));
}

// errors and host traps (exit) put the reason after the backtrace
std::string reasonOf(const std::string& full) {
    const size_t cause = full.rfind("Caused by:");
    if (cause == std::string::npos) return full;
    std::string out = full.substr(cause + 10);
    out.erase(0, out.find_first_not_of(" \t\r\n"));
    return out;
}

std::string take(wasmtime_error_t* error) {
    wasm_name_t text;
    wasmtime_error_message(error, &text);
    std::string out(text.data, text.size);
    wasm_byte_vec_delete(&text);
    wasmtime_error_delete(error);
    return reasonOf(out);
}

// short words for the status bar, the full trap goes to the log
const char* describeTrap(wasmtime_trap_code_t code) {
    switch (code) {
    case WASMTIME_TRAP_CODE_STACK_OVERFLOW: return "ran out of stack";
    case WASMTIME_TRAP_CODE_MEMORY_OUT_OF_BOUNDS: return "read or wrote out of bounds of its memory";
    case WASMTIME_TRAP_CODE_HEAP_MISALIGNED: return "made a misaligned memory access";
    case WASMTIME_TRAP_CODE_TABLE_OUT_OF_BOUNDS:
    case WASMTIME_TRAP_CODE_INDIRECT_CALL_TO_NULL:
    case WASMTIME_TRAP_CODE_BAD_SIGNATURE: return "called a bad function pointer";
    case WASMTIME_TRAP_CODE_INTEGER_OVERFLOW: return "overflowed an integer division";
    case WASMTIME_TRAP_CODE_INTEGER_DIVISION_BY_ZERO: return "divided by zero";
    case WASMTIME_TRAP_CODE_BAD_CONVERSION_TO_INTEGER: return "converted an out of range number to an integer";
    case WASMTIME_TRAP_CODE_UNREACHABLE_CODE_REACHED: return "hit unreachable code (an abort or failed assert)";
    default: return nullptr;
    }
}

std::string take(wasm_trap_t* trap, int budgetMs) {
    wasm_message_t text;
    wasm_trap_message(trap, &text);
    std::string full(text.data, text.size);
    wasm_byte_vec_delete(&text);
    while (!full.empty() && full.back() == '\0') full.pop_back();
    std::string out = reasonOf(full);
    wasmtime_trap_code_t code;
    if (wasmtime_trap_code(trap, &code)) {
        if (code == WASMTIME_TRAP_CODE_INTERRUPT) {
            out = "took longer than " + std::to_string(budgetMs) + " ms";
        } else if (const char* words = describeTrap(code)) {
            out = words;
            if (!full.empty()) qInfo().noquote() << "[Plugins] trap:" << QString::fromStdString(full.substr(0, 2000));
        }
    }
    wasm_trap_delete(trap);
    return out;
}

bool isWasi(const std::string& module) {
    return module == "wasi_snapshot_preview1" || module == "wasi_unstable";
}

std::string nameOf(const wasm_name_t* name) {
    return name ? std::string(name->data, name->size) : std::string();
}

// plugins get no real imports. wasi functions exist so a module built against
// wasi-libc still links, but they all fail except stdout/stderr going to the log
struct Stub {
    enum Kind { Exit, Write, Missing } kind = Missing;
    std::string plugin;
    std::vector<wasmtime_valkind_t> results;
    size_t logged = 0;
};

bool readU32(const uint8_t* data, size_t size, uint64_t at, uint32_t& value) {
    if (at + 4 > size) return false;
    std::memcpy(&value, data + at, 4);
    return true;
}

int32_t writeToLog(Stub& stub, wasmtime_caller_t* caller, const wasmtime_val_t* args) {
    constexpr int32_t kBadFile = 8;
    constexpr int32_t kFault = 21;
    const int32_t fd = args[0].of.i32;
    if (fd != 1 && fd != 2) return kBadFile;
    wasmtime_extern_t memory;
    if (!wasmtime_caller_export_get(caller, "memory", 6, &memory) || memory.kind != WASMTIME_EXTERN_MEMORY) {
        return kFault;
    }
    wasmtime_context_t* context = wasmtime_caller_context(caller);
    uint8_t* data = wasmtime_memory_data(context, &memory.of.memory);
    const size_t size = wasmtime_memory_data_size(context, &memory.of.memory);
    const uint64_t vectors = uint32_t(args[1].of.i32);
    const uint32_t count = std::min<uint32_t>(uint32_t(args[2].of.i32), 64);
    uint64_t total = 0;
    std::string text;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t at = 0, length = 0;
        if (!readU32(data, size, vectors + i * 8ull, at) || !readU32(data, size, vectors + i * 8ull + 4, length)) {
            return kFault;
        }
        if (uint64_t(at) + length > size) return kFault;
        total += length;
        if (stub.logged + text.size() < kLogLimit) {
            text.append(reinterpret_cast<const char*>(data + at),
                        std::min<size_t>(length, kLogLimit - stub.logged - text.size()));
        }
    }
    const uint64_t written = uint32_t(args[3].of.i32);
if (uint64_t(written) + 4 > size) return kFault;
    const uint32_t claimed = uint32_t(std::min<uint64_t>(total, UINT32_MAX));
    std::memcpy(data + written, &claimed, 4);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    if (!text.empty()) {
        stub.logged += text.size();
        qInfo().noquote() << "[Plugins]" << QString::fromStdString(stub.plugin) + ":" << QString::fromUtf8(text);
    }
    return 0;
}

wasm_trap_t* wasiStub(void* env, wasmtime_caller_t* caller, const wasmtime_val_t* args, size_t argCount,
                      wasmtime_val_t* results, size_t resultCount) {
    auto& stub = *static_cast<Stub*>(env);
    if (stub.kind == Stub::Exit) {
        const std::string text = "called exit(" + std::to_string(argCount ? args[0].of.i32 : 0) + ")";
        return wasmtime_trap_new(text.data(), text.size());
    }
    constexpr int32_t kNotSupported = 52;
    int32_t status = kNotSupported;
    if (stub.kind == Stub::Write && argCount == 4) status = writeToLog(stub, caller, args);
    for (size_t i = 0; i < resultCount && i < stub.results.size(); ++i) {
        results[i].kind = stub.results[i];
        results[i].of.i64 = 0;
    }
    if (resultCount == 1 && results[0].kind == WASMTIME_I32) results[0].of.i32 = status;
    return nullptr;
}

bool numericKind(wasm_valkind_t kind, wasmtime_valkind_t& out) {
    switch (kind) {
    case WASM_I32: out = WASMTIME_I32; return true;
    case WASM_I64: out = WASMTIME_I64; return true;
    case WASM_F32: out = WASMTIME_F32; return true;
    case WASM_F64: out = WASMTIME_F64; return true;
    default: return false;
    }
}

struct Instance {
    wasmtime_store_t* store = nullptr;
    wasmtime_memory_t memory{};
    wasmtime_func_t describe{};
    wasmtime_func_t frame{};
    wasmtime_func_t setParam{};
    wasmtime_func_t process{};
    bool hasSetParam = false;
    uint64_t lastUse = 0;

    Instance() = default;
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;
    ~Instance() {
        if (store) wasmtime_store_delete(store);
    }
    wasmtime_context_t* context() const { return wasmtime_store_context(store); }
};

struct Module {
    std::string name;
    wasmtime_module_t* module = nullptr;
    std::string failure;
    std::map<std::string, std::unique_ptr<Instance>> instances;

    Module() = default;
    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;
    ~Module() {
        instances.clear();
        if (module) wasmtime_module_delete(module);
    }
};

struct Runtime {
    std::mutex mutex;
    wasm_engine_t* engine = nullptr;
    std::map<std::string, std::unique_ptr<Module>> modules;
    uint64_t uses = 0;
    bool closed = false;

    // epoch interruption needs something to move the clock while wasm runs
    std::mutex tickMutex;
    std::condition_variable tickWake;
    int running = 0;
    bool stopping = false;
    std::thread ticker;

    ~Runtime() {
        // shutdown() normally ran already. joining here can hang windows at
        // exit (loader lock), so let the os have the thread, engine and modules
        if (!ticker.joinable()) return;
        {
            std::lock_guard<std::mutex> lock(tickMutex);
            stopping = true;
        }
        tickWake.notify_all();
        ticker.detach();
        new std::map<std::string, std::unique_ptr<Module>>(std::move(modules));
    }
};

Runtime& runtime() {
    static Runtime instance;
    return instance;
}

// sleeps are coarse on windows (about 15 ms), so the epoch follows the real
// clock instead of counting wakeups
void tick(Runtime* r) {
    using Clock = std::chrono::steady_clock;
    constexpr auto period = std::chrono::milliseconds(kTickMs);
    std::unique_lock<std::mutex> lock(r->tickMutex);
    auto next = Clock::now() + period;
    while (!r->stopping) {
        if (r->running == 0) {
            r->tickWake.wait(lock);
            next = Clock::now() + period;
            continue;
        }
        lock.unlock();
        std::this_thread::sleep_until(next);
        for (const auto now = Clock::now(); next <= now; next += period) {
            wasmtime_engine_increment_epoch(r->engine);
        }
        lock.lock();
    }
}

class Watchdog {
public:
    explicit Watchdog(Runtime& r) : r(r) {
        std::lock_guard<std::mutex> lock(r.tickMutex);
        if (r.running++ == 0) r.tickWake.notify_one();
    }
    ~Watchdog() {
        std::lock_guard<std::mutex> lock(r.tickMutex);
        --r.running;
    }

private:
    Runtime& r;
};

uint64_t ticksFor(int budgetMs) {
    return uint64_t(std::max(1, (budgetMs + kTickMs - 1) / kTickMs)) + 1;
}

bool ensureEngine(Runtime& r, std::string& error) {
    if (r.closed) {
        error = "Z is shutting down";
        return false;
    }
    if (r.engine) return true;
    wasm_config_t* config = wasm_config_new();
    wasmtime_config_epoch_interruption_set(config, true);
    r.engine = wasm_engine_new_with_config(config);
    if (!r.engine) {
        error = "the WebAssembly runtime did not start";
        return false;
    }
    r.ticker = std::thread(tick, &r);
    return true;
}

bool call(Runtime& r, Instance& instance, const wasmtime_func_t& function, const wasmtime_val_t* args,
          size_t argCount, wasmtime_val_t* results, size_t resultCount, int budgetMs, std::string& error) {
    wasmtime_context_t* context = instance.context();
    wasmtime_context_set_epoch_deadline(context, ticksFor(budgetMs));
    wasm_trap_t* trap = nullptr;
    wasmtime_error_t* failed = nullptr;
    {
        Watchdog watch(r);
        failed = wasmtime_func_call(context, &function, args, argCount, results, resultCount, &trap);
    }
    if (failed) {
        error = take(failed);
        return false;
    }
    if (trap) {
        error = take(trap, budgetMs);
        return false;
    }
    return true;
}

using Kinds = std::vector<wasm_valkind_t>;

bool hasSignature(wasmtime_context_t* context, const wasmtime_func_t& function, const Kinds& params,
                  const Kinds& results) {
    wasm_functype_t* type = wasmtime_func_type(context, &function);
    const auto matches = [](const wasm_valtype_vec_t* have, const Kinds& want) {
        if (have->size != want.size()) return false;
        size_t i = 0;
        for (const wasm_valkind_t kind : want) {
            if (wasm_valtype_kind(have->data[i++]) != kind) return false;
        }
        return true;
    };
    const bool ok = matches(wasm_functype_params(type), params) && matches(wasm_functype_results(type), results);
    wasm_functype_delete(type);
    return ok;
}

// every import must be a wasi function with plain number arguments
bool checkImports(const wasmtime_module_t* module, std::string& error) {
    wasm_importtype_vec_t imports;
    wasmtime_module_imports(module, &imports);
    bool ok = true;
    for (size_t i = 0; i < imports.size && ok; ++i) {
        const wasm_importtype_t* import = imports.data[i];
        const std::string from = nameOf(wasm_importtype_module(import));
        const std::string name = nameOf(wasm_importtype_name(import));
        const wasm_externtype_t* type = wasm_importtype_type(import);
        ok = isWasi(from) && wasm_externtype_kind(type) == WASM_EXTERN_FUNC;
        if (ok) {
            const wasm_functype_t* function = wasm_externtype_as_functype_const(type);
            for (const wasm_valtype_vec_t* list : {wasm_functype_params(function), wasm_functype_results(function)}) {
                for (size_t k = 0; k < list->size && ok; ++k) {
                    wasmtime_valkind_t unused;
                    ok = numericKind(wasm_valtype_kind(list->data[k]), unused);
                }
            }
        }
        if (!ok) error = "imports " + from + "." + name + ", and plugins can't import anything";
    }
    wasm_importtype_vec_delete(&imports);
    return ok;
}

Module* loadModule(Runtime& r, const std::string& path, std::string& error) {
    const auto found = r.modules.find(path);
    if (found != r.modules.end()) {
        error = found->second->failure;
        return found->second->module ? found->second.get() : nullptr;
    }
    auto module = std::make_unique<Module>();
    module->name = QFileInfo(QString::fromStdString(path)).fileName().toStdString();
    QFile file(QString::fromStdString(path));
    if (!file.open(QIODevice::ReadOnly)) {
        module->failure = "could not be read";
    } else if (file.size() > kModuleSizeLimit) {
        module->failure = "is bigger than 64 MB";
    } else {
        const QByteArray bytes = file.readAll();
        if (wasmtime_error_t* failed = wasmtime_module_new(r.engine, reinterpret_cast<const uint8_t*>(bytes.constData()),
                                                            size_t(bytes.size()), &module->module)) {
            module->failure = "is not a WebAssembly module Z can run: " + firstLine(take(failed));
            module->module = nullptr;
        } else {
            checkImports(module->module, module->failure);
        }
    }
    error = module->failure;
    Module* loaded = module.get();
    r.modules.emplace(path, std::move(module));
    return loaded->failure.empty() ? loaded : nullptr;
}

std::unique_ptr<Instance> instantiate(Runtime& r, Module& module, std::string& error) {
    auto instance = std::make_unique<Instance>();
    instance->store = wasmtime_store_new(r.engine, nullptr, nullptr);
    // one memory and one table, nothing past the memory limit
    wasmtime_store_limiter(instance->store, int64_t(kMemoryLimit), 100000, 1, 1, 1);
    wasmtime_context_t* context = instance->context();

    std::vector<wasmtime_extern_t> imports;
    wasm_importtype_vec_t types;
    wasmtime_module_imports(module.module, &types);
    for (size_t i = 0; i < types.size; ++i) {
        const std::string name = nameOf(wasm_importtype_name(types.data[i]));
        const wasm_functype_t* type = wasm_externtype_as_functype_const(wasm_importtype_type(types.data[i]));
        auto stub = std::make_unique<Stub>();
        stub->kind = name == "proc_exit" ? Stub::Exit : name == "fd_write" ? Stub::Write : Stub::Missing;
        stub->plugin = module.name;
        const wasm_valtype_vec_t* results = wasm_functype_results(type);
        for (size_t k = 0; k < results->size; ++k) {
            wasmtime_valkind_t kind = WASMTIME_I32;
            numericKind(wasm_valtype_kind(results->data[k]), kind);
            stub->results.push_back(kind);
        }
        wasmtime_extern_t item;
        item.kind = WASMTIME_EXTERN_FUNC;
        wasmtime_func_new(context, type, wasiStub, stub.release(),
                          [](void* env) { delete static_cast<Stub*>(env); }, &item.of.func);
        imports.push_back(item);
    }
    wasm_importtype_vec_delete(&types);

    wasmtime_instance_t created;
    wasm_trap_t* trap = nullptr;
    wasmtime_error_t* failed = nullptr;
    wasmtime_context_set_epoch_deadline(context, ticksFor(kSetupBudgetMs));
    {
        Watchdog watch(r);
        failed = wasmtime_instance_new(context, module.module, imports.data(), imports.size(), &created, &trap);
    }
    if (failed) {
        error = "could not start: " + firstLine(take(failed));
        return nullptr;
    }
    if (trap) {
        error = "crashed while starting: " + firstLine(take(trap, kSetupBudgetMs));
        return nullptr;
    }

    const auto exported = [&](const char* name, wasmtime_extern_kind_t kind, wasmtime_extern_t& item) {
        return wasmtime_instance_export_get(context, &created, name, std::strlen(name), &item) && item.kind == kind;
    };
    wasmtime_extern_t item;
    if (!exported("memory", WASMTIME_EXTERN_MEMORY, item)) {
        error = "does not export its memory";
        return nullptr;
    }
    instance->memory = item.of.memory;

    struct Required {
        const char* name;
        wasmtime_func_t* function;
        Kinds params;
        Kinds results;
    };
    const Required required[] = {
        {"z_describe", &instance->describe, {}, {WASM_I32}},
        {"z_frame", &instance->frame, {WASM_I32, WASM_I32}, {WASM_I32}},
        {"z_process", &instance->process, {WASM_I32, WASM_I32, WASM_F64}, {WASM_I32}},
    };
    for (const auto& want : required) {
        if (!exported(want.name, WASMTIME_EXTERN_FUNC, item) ||
            !hasSignature(context, item.of.func, want.params, want.results)) {
            error = std::string("does not export ") + want.name + " the way plugins/README.md describes";
            return nullptr;
        }
        *want.function = item.of.func;
    }
    if (exported("z_set_param", WASMTIME_EXTERN_FUNC, item)) {
        if (!hasSignature(context, item.of.func, {WASM_I32, WASM_F32}, {})) {
            error = "exports z_set_param with the wrong arguments";
            return nullptr;
        }
        instance->setParam = item.of.func;
        instance->hasSetParam = true;
    }

    // wasi reactors run their constructors here
    if (exported("_initialize", WASMTIME_EXTERN_FUNC, item) && hasSignature(context, item.of.func, {}, {})) {
        std::string why;
        if (!call(r, *instance, item.of.func, nullptr, 0, nullptr, 0, kSetupBudgetMs, why)) {
            error = "crashed while starting: " + firstLine(why);
            return nullptr;
        }
    }
    wasmtime_val_t version;
    if (!exported("z_abi_version", WASMTIME_EXTERN_FUNC, item) ||
        !hasSignature(context, item.of.func, {}, {WASM_I32})) {
        error = "does not export z_abi_version";
        return nullptr;
    }
    std::string why;
    if (!call(r, *instance, item.of.func, nullptr, 0, &version, 1, kSetupBudgetMs, why)) {
        error = "crashed in z_abi_version: " + firstLine(why);
        return nullptr;
    }
    if (version.of.i32 != kAbiVersion) {
        error = "was built for plugin version " + std::to_string(version.of.i32) + ", Z runs version " +
                std::to_string(kAbiVersion);
        return nullptr;
    }
    return instance;
}

Instance* instanceFor(Runtime& r, Module& module, const std::string& key, std::string& error) {
    auto found = module.instances.find(key);
    if (found == module.instances.end()) {
        if (module.instances.size() >= kInstancesPerModule) {
            const auto oldest = std::min_element(module.instances.begin(), module.instances.end(),
                [](const auto& a, const auto& b) { return a.second->lastUse < b.second->lastUse; });
            module.instances.erase(oldest);
        }
        auto created = instantiate(r, module, error);
        if (!created) return nullptr;
        found = module.instances.emplace(key, std::move(created)).first;
    }
    found->second->lastUse = ++r.uses;
    return found->second.get();
}

void copyRows(uint8_t* to, const uint8_t* from, int width, int height, bool flip) {
    const size_t rowBytes = size_t(width) * 4;
    if (!flip) {
        std::memcpy(to, from, rowBytes * size_t(height));
        return;
    }
    for (int y = 0; y < height; ++y) {
        std::memcpy(to + size_t(y) * rowBytes, from + size_t(height - 1 - y) * rowBytes, rowBytes);
    }
}

} // namespace

bool available() { return true; }

bool describe(const std::string& path, std::string& header, std::string& error) {
    Runtime& r = runtime();
    std::lock_guard<std::mutex> lock(r.mutex);
    if (!ensureEngine(r, error)) return false;
    Module* module = loadModule(r, path, error);
    if (!module) return false;
    if (!module->failure.empty()) {
        error = module->failure;
        return false;
    }
    // a throwaway instance, effects get their own
    const auto instance = instantiate(r, *module, error);
    if (!instance) return false;
    wasmtime_val_t result;
    std::string why;
    if (!call(r, *instance, instance->describe, nullptr, 0, &result, 1, kSetupBudgetMs, why)) {
        error = "crashed in z_describe: " + firstLine(why);
        return false;
    }
    wasmtime_context_t* context = instance->context();
    const uint8_t* data = wasmtime_memory_data(context, &instance->memory);
    const size_t size = wasmtime_memory_data_size(context, &instance->memory);
    const uint64_t at = uint32_t(result.of.i32);
    if (at == 0 || at >= size) {
        error = "z_describe returned a pointer outside the plugin's memory";
        return false;
    }
    const size_t room = std::min<size_t>(size - at, kHeaderLimit);
    const auto* end = static_cast<const uint8_t*>(std::memchr(data + at, 0, room));
    if (!end) {
        error = "z_describe text has no end or is longer than 64 KB";
        return false;
    }
    header.assign(reinterpret_cast<const char*>(data + at), size_t(end - (data + at)));
    return true;
}

bool process(const std::string& path, const std::string& instanceKey, const Frame& frame,
             const std::vector<float>& params, double time, int budgetMs, std::string* error) {
    if (!frame.rgba || frame.width <= 0 || frame.height <= 0) return false;
    const uint64_t bytes = uint64_t(frame.width) * uint64_t(frame.height) * 4;
    if (bytes > kMemoryLimit / 2) return false;

    Runtime& r = runtime();
    std::lock_guard<std::mutex> lock(r.mutex);
    std::string why;
    if (!ensureEngine(r, why)) return false;
    Module* module = loadModule(r, path, why);
    if (!module || !module->failure.empty()) return false;

    // reasons read as "it ..." in the status bar, the log also says where
    const auto stop = [&](const std::string& reason, const char* where) {
        module->failure = firstLine(reason);
        module->instances.erase(instanceKey);
        qWarning().noquote() << "[Plugins]" << QString::fromStdString(module->name) << "was switched off in" << where
                             << "-" << QString::fromStdString(reason);
        if (error) *error = module->failure;
        return false;
    };

    Instance* instance = instanceFor(r, *module, instanceKey, why);
    if (!instance) return stop(why, "setup");
    wasmtime_context_t* context = instance->context();

    wasmtime_val_t args[3];
    wasmtime_val_t result;
    args[0].kind = WASMTIME_I32;
    args[0].of.i32 = frame.width;
    args[1].kind = WASMTIME_I32;
    args[1].of.i32 = frame.height;
    if (!call(r, *instance, instance->frame, args, 2, &result, 1, budgetMs, why)) return stop(why, "z_frame");
    const uint64_t at = uint32_t(result.of.i32);
    if (at == 0) {
        return stop("had no memory for a " + std::to_string(frame.width) + "x" + std::to_string(frame.height) + " frame",
                    "z_frame");
    }
    if (at + bytes > wasmtime_memory_data_size(context, &instance->memory)) {
        return stop("gave Z a frame buffer outside its memory", "z_frame");
    }
    copyRows(wasmtime_memory_data(context, &instance->memory) + at, frame.rgba, frame.width, frame.height,
             frame.bottomUp);

    if (instance->hasSetParam) {
        for (size_t i = 0; i < params.size(); ++i) {
            wasmtime_val_t param[2];
            param[0].kind = WASMTIME_I32;
            param[0].of.i32 = int32_t(i);
            param[1].kind = WASMTIME_F32;
            param[1].of.f32 = params[i];
            if (!call(r, *instance, instance->setParam, param, 2, nullptr, 0, budgetMs, why)) {
                return stop(why, "z_set_param");
            }
        }
    }

    args[2].kind = WASMTIME_F64;
    args[2].of.f64 = time;
    if (!call(r, *instance, instance->process, args, 3, &result, 1, budgetMs, why)) {
        return stop(why, "z_process");
    }
    // the memory can grow and move during the call
    if (at + bytes > wasmtime_memory_data_size(context, &instance->memory)) {
        return stop("left the frame outside its memory", "z_process");
    }
    if (result.of.i32 != 0) return false;
    copyRows(frame.rgba, wasmtime_memory_data(context, &instance->memory) + at, frame.width, frame.height,
             frame.bottomUp);
    return true;
}

std::string failure(const std::string& path) {
    Runtime& r = runtime();
    std::lock_guard<std::mutex> lock(r.mutex);
    const auto found = r.modules.find(path);
    return found == r.modules.end() ? std::string() : found->second->failure;
}

void unloadAll() {
    Runtime& r = runtime();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.modules.clear();
}

void shutdown() {
    Runtime& r = runtime();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.modules.clear();
    r.closed = true;
    if (r.ticker.joinable()) {
        {
            std::lock_guard<std::mutex> tickLock(r.tickMutex);
            r.stopping = true;
        }
        r.tickWake.notify_all();
        r.ticker.join();
    }
    if (r.engine) {
        wasm_engine_delete(r.engine);
        r.engine = nullptr;
    }
}

} // namespace SandboxPlugins

#endif
