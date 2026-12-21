#pragma once
#include "capture.hpp"
#include <array>
#include <atomic>
#include <util/base.h>

// LLVM-MinGW's SAL headers omit this annotation. Keep the upstream C ABI
// header unchanged; Windows ships different versions of the runtime.
#ifndef _Frees_ptr_opt_
#define _Frees_ptr_opt_
#endif
#include "camera_onnxruntime_c_api.h"

// One in-flight frame. OBS never waits for model loading or inference, and a
// slow CPU cannot build up a queue of stale masks behind the live camera.
class CameraPerson {
public:
  static constexpr uint32_t side = 256;
  enum class State { Loading, Idle, Pending, Result, Unsupported, Stop };

private:
  static constexpr size_t plane = side * side;
  std::array<float, 3 * plane> rgb;
  std::array<float, plane> alpha;
  std::atomic<State> state{State::Loading};
  std::thread worker;

  struct Model {
    HMODULE dll = nullptr;
    const OrtApi *api = nullptr;
    OrtEnv *env = nullptr;
    OrtSessionOptions *options = nullptr;
    OrtSession *session = nullptr;
    OrtMemoryInfo *memory = nullptr;
    OrtValue *input = nullptr, *output = nullptr;

    ~Model() {
      if (api) {
        api->ReleaseValue(output);
        api->ReleaseValue(input);
        api->ReleaseMemoryInfo(memory);
        api->ReleaseSession(session);
        api->ReleaseSessionOptions(options);
        api->ReleaseEnv(env);
      }
      if (dll)
        FreeLibrary(dll);
    }

    bool ok(OrtStatus *error) const {
      if (!error)
        return true;
      blog(LOG_WARNING, "Camera person mask: %s", api->GetErrorMessage(error));
      api->ReleaseStatus(error);
      return false;
    }

    bool open(const fs::path &path, CameraPerson &buffers) {
      // Accept an app-local official CPU runtime on older Windows releases.
      // Never search the working directory or PATH for an inference DLL.
      dll = LoadLibraryExW(L"onnxruntime.dll", nullptr,
                           LOAD_LIBRARY_SEARCH_APPLICATION_DIR |
                               LOAD_LIBRARY_SEARCH_SYSTEM32);
      if (!dll)
        return false;
      auto base = reinterpret_cast<decltype(&OrtGetApiBase)>(
          GetProcAddress(dll, "OrtGetApiBase"));
      if (!base || !(api = base()->GetApi(ORT_API_VERSION)))
        return false;
      const int64_t inShape[] = {1, 3, side, side};
      const int64_t outShape[] = {1, 1, side, side};
      return ok(api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "T-Rex Camera", &env)) &&
             ok(api->DisableTelemetryEvents(env)) &&
             ok(api->CreateSessionOptions(&options)) &&
             ok(api->SetIntraOpNumThreads(options, 1)) &&
             ok(api->CreateSession(env, path.c_str(), options, &session)) &&
             ok(api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault,
                                         &memory)) &&
             ok(api->CreateTensorWithDataAsOrtValue(
                 memory, buffers.rgb.data(), sizeof(buffers.rgb), inShape, 4,
                 ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input)) &&
             ok(api->CreateTensorWithDataAsOrtValue(
                 memory, buffers.alpha.data(), sizeof(buffers.alpha), outShape, 4,
                 ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &output));
    }

    bool predict() {
      const char *inName = "pixel_values", *outName = "alphas";
      return ok(api->Run(session, nullptr, &inName, &input, 1, &outName, 1,
                         &output));
    }
  };

  void run(const fs::path &path) {
    Model model;
    if (!model.open(path, *this)) {
      state = State::Unsupported;
      return;
    }
    State expected = State::Loading;
    if (!state.compare_exchange_strong(expected, State::Idle))
      return; // Camera closed during initialization.
    for (;;) {
      auto current = state.load();
      if (current == State::Stop)
        return;
      if (current != State::Pending) {
        state.wait(current);
        continue;
      }
      if (!model.predict()) {
        state = State::Unsupported;
        return;
      }
      expected = State::Pending;
      if (!state.compare_exchange_strong(expected, State::Result))
        return;
    }
  }

public:
  explicit CameraPerson(fs::path path)
      : worker(&CameraPerson::run, this, std::move(path)) {}
  ~CameraPerson() {
    state = State::Stop;
    state.notify_one();
    worker.join();
  }

  State phase() const { return state.load(); }

  // Called on the graphics thread, only when the worker has yielded ownership.
  bool submit(gs_stagesurf_t *previous) {
    uint8_t *pixels;
    uint32_t pitch;
    if (!gs_stagesurface_map(previous, &pixels, &pitch))
      return false;
    // MediaPipe's ONNX export takes planar RGB in [0, 1]. The staging
    // texture is explicitly RGBA regardless of the DirectShow pixel format.
    for (size_t y = 0; y < side; ++y) {
      auto row = pixels + pitch * y;
      for (size_t x = 0; x < side; ++x) {
        auto i = y * side + x;
        rgb[i] = row[4 * x] / 255.f;
        rgb[plane + i] = row[4 * x + 1] / 255.f;
        rgb[2 * plane + i] = row[4 * x + 2] / 255.f;
      }
    }
    gs_stagesurface_unmap(previous);
    state = State::Pending;
    state.notify_one();
    return true;
  }

  void receive(gs_texture_t *mask) {
    gs_texture_set_image(mask, reinterpret_cast<const uint8_t *>(alpha.data()),
                         side * sizeof(float), false);
    state = State::Idle;
  }
};
