#pragma once

#if defined(_WIN32) && !defined(_MSC_VER)
#define _Return_type_success_(expression)
#endif
#include "../third_party/onnxruntime/onnxruntime_c_api.h"
#if defined(_WIN32) && !defined(_MSC_VER)
#undef _Return_type_success_
#endif
#include <array>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace onion {
class ModelRuntime {
    static inline int moduleAnchor = 0;
    const OrtApi* api = nullptr;
    OrtEnv* env = nullptr;
    OrtSessionOptions* options = nullptr;
    OrtMemoryInfo* memory = nullptr;
    std::filesystem::path assets;

    struct Library {
        using GetBase = const OrtApiBase* (ORT_API_CALL*)();
        GetBase getBase{};
        std::filesystem::path path;
    };

    static Library loadLibrary() {
        std::filesystem::path directory;
#ifdef _WIN32
        HMODULE self = nullptr;
        std::array<wchar_t, 32768> filename{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&moduleAnchor), &self))
            return {};
        const auto size = GetModuleFileNameW(self, filename.data(), DWORD(filename.size()));
        if (!size || size >= filename.size())
            return {};
        directory = std::filesystem::path(std::wstring(filename.data(), size)).parent_path();
        // Pin the runtime for the host process. Releasing individual sessions is safe.
        const auto lib = LoadLibraryExW((directory / L"onnxruntime.dll").c_str(), nullptr,
                                       LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        auto symbol = lib ? GetProcAddress(lib, "OrtGetApiBase") : nullptr;
#else
        Dl_info self{};
        if (!dladdr(&moduleAnchor, &self))
            return {};
        directory = std::filesystem::path(self.dli_fname).parent_path();
        #ifdef __APPLE__
        const auto lib = dlopen((directory / "libonnxruntime.dylib").c_str(), RTLD_NOW | RTLD_LOCAL);
#else
        const auto lib = dlopen("libonnxruntime.so.1.21", RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
#endif
        auto symbol = lib ? dlsym(lib, "OrtGetApiBase") : nullptr;
#endif
        return {reinterpret_cast<Library::GetBase>(symbol), directory.parent_path() / "Resources"};
    }

    void check(OrtStatus* status) const {
        if (!status)
            return;
        const std::string message = api->GetErrorMessage(status);
        api->ReleaseStatus(status);
        throw std::runtime_error(message);
    }

public:
    ModelRuntime() = default;
    ModelRuntime(const ModelRuntime&) = delete;
    ModelRuntime& operator=(const ModelRuntime&) = delete;

    void open() {
        if (memory)
            return;
        static const auto library = loadLibrary();
        if (!library.getBase || !(api = library.getBase()->GetApi(ORT_API_VERSION)))
            throw std::runtime_error("ONNX Runtime unavailable");
        assets = library.path;
        if (!env)
            check(api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "OniOnBSC", &env));
        if (!options) {
            check(api->CreateSessionOptions(&options));
            check(api->SetIntraOpNumThreads(options, 1));
            check(api->SetInterOpNumThreads(options, 1));
        }
        check(api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memory));
    }

    ~ModelRuntime() {
        if (memory) api->ReleaseMemoryInfo(memory);
        if (options) api->ReleaseSessionOptions(options);
        if (env) api->ReleaseEnv(env);
    }

    struct SessionDeleter {
        const OrtApi* api;
        void operator()(OrtSession* value) const { api->ReleaseSession(value); }
    };
    using Session = std::unique_ptr<OrtSession, SessionDeleter>;

    Session session(const char* name) {
        open();
        OrtSession* value{};
        check(api->CreateSession(env, (assets / name).c_str(), options, &value));
        return Session(value, {api});
    }

    const std::filesystem::path& resourceDirectory() const { return assets; }

    struct Tensor {
        std::vector<int64_t> shape;
        std::vector<float> values;
    };
    template<size_t N, size_t D>
    std::array<Tensor, N> run(const Session& model, const char* inputName,
                              std::vector<float>& input, const std::array<int64_t, D>& dims,
                              const std::array<const char*, N>& heads) const {
        struct Value {
            const OrtApi* api;
            void operator()(OrtValue* p) const { api->ReleaseValue(p); }
        };
        struct Type {
            const OrtApi* api;
            void operator()(OrtTensorTypeAndShapeInfo* p) const { api->ReleaseTensorTypeAndShapeInfo(p); }
        };
        OrtValue* raw{};
        check(api->CreateTensorWithDataAsOrtValue(memory, input.data(), input.size() * sizeof(float),
                    dims.data(), dims.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &raw));
        const std::unique_ptr<OrtValue, Value> value(raw, {api});
        const OrtValue* argument = value.get();
        std::array<OrtValue*, N> returns{};
        auto status = api->Run(model.get(), nullptr, &inputName, &argument, 1,
                              heads.data(), N, returns.data());
        std::array<std::unique_ptr<OrtValue, Value>, N> outputs{};
        for (size_t i = 0; i < N; ++i)
            outputs[i] = std::unique_ptr<OrtValue, Value>(returns[i], {api});
        check(status);
        std::array<Tensor, N> result;
        for (size_t i = 0; i < N; ++i) {
            OrtTensorTypeAndShapeInfo* info{};
            check(api->GetTensorTypeAndShape(outputs[i].get(), &info));
            const std::unique_ptr<OrtTensorTypeAndShapeInfo, Type> type(info, {api});
            ONNXTensorElementDataType element{};
            size_t dimsCount = 0, count = 0;
            check(api->GetTensorElementType(info, &element));
            check(api->GetDimensionsCount(info, &dimsCount));
            check(api->GetTensorShapeElementCount(info, &count));
            if (element != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || count > 50000000 || dimsCount > 5)
                throw std::runtime_error("Unexpected AI output");
            result[i].shape.resize(dimsCount);
            check(api->GetDimensions(info, result[i].shape.data(), dimsCount));
            void* data{};
            check(api->GetTensorMutableData(outputs[i].get(), &data));
            const auto* samples = static_cast<const float*>(data);
            result[i].values.assign(samples, samples + count);
        }
        return result;
    }
};
} // namespace onion
