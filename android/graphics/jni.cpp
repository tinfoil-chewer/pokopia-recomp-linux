// SPDX-License-Identifier: GPL-3.0-or-later
#include <android/log.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include <condition_variable>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>

#include "platform_window.h"
#include "slice.h"
#include "window_handoff.h"
#include "nxrt/config.h"
#include "nxrt/lifecycle.h"
#include "nxrt/memory_telemetry.h"
#ifdef NXRT_ANDROID_GUEST_PROBE
#include "guest_scene.h"
#include "nvn_app.h"
#include "nxrt/nvn_backend.h"
#endif

namespace {
constexpr const char* tag = "PokopiaGraphics";

class Controller {
public:
    Controller() : worker_([this] { run(); }) {}
    ~Controller() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
            changed_.notify_one();
        }
        worker_.join();
    }

    // Takes the caller's ANativeWindow_fromSurface reference; never waits for GPU work.
    void surface(nxrt::external::NativeWindow window) {
        std::lock_guard lock(mutex_);
        requested_ = std::move(window);
        changed_locked();
    }

    void active(bool active) {
        std::lock_guard lock(mutex_);
        if (active_ == active) return;
        active_ = active;
        changed_locked();
    }

    std::string status() {
        std::lock_guard lock(mutex_);
        return status_;
    }

private:
    void changed_locked() {
        mailbox_.publish(owner_, requested_, active_, active_);
        generation_ = mailbox_.snapshot().generation;
        status_ = "NOT_READY: surface/lifecycle transition\nGuest NVN readiness: false";
        changed_.notify_one();
    }

    void publish(uint64_t generation, const std::string& message, bool failure = false) {
        std::lock_guard lock(mutex_);
        if (generation_ != generation) return;
        status_ = message;
        __android_log_write(failure ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, tag, message.c_str());
    }

    void run() {
#ifdef NXRT_ANDROID_GUEST_PROBE
        std::unique_ptr<nvnapp::App> guest;
        std::unique_ptr<nvnapp::App::CmdBuf> present_command;
        nxrt::gfx::Device* device = nullptr;
        nxrt::gfx::Renderer* renderer = nullptr;
#else
        std::unique_ptr<nxrt::gfx::Device> device;
        std::unique_ptr<nxrt::gfx::Renderer> renderer;
#endif
        uint64_t handled = 0;
        uint64_t device_creates = 0, renderer_creates = 0;
        for (;;) {
            nxrt::external::WindowRequest request;
            uint64_t generation;
            {
                std::unique_lock lock(mutex_);
                changed_.wait(lock, [&] { return stop_ || generation_ != handled; });
                if (stop_) break;
                generation = handled = generation_;
                request = mailbox_.snapshot();
            }
            std::string error;
            const auto suspension = nxrt::lifecycle::set_suspended(true);
            if (!nxrt::lifecycle::wait_suspended(suspension, 5000)) {
                publish(generation, "FAIL: guest quiescence acknowledgement timed out", true);
                continue;
            }
            if (!renderer) {
#ifdef NXRT_ANDROID_GUEST_PROBE
                present_command.reset();
                guest.reset();
                device = nullptr;
#else
                device.reset();
#endif
            }
            using nxrt::external::WindowTransition;
            auto transition = WindowTransition::Failed;
#ifdef NXRT_ANDROID_GUEST_PROBE
            if (renderer) {
                if (!nxrt::nvn::backend_surface_control([&](nxrt::gfx::Renderer& owned, std::string& detail) {
                        transition = handoff_.apply(request, &owned, detail);
                        return transition != WindowTransition::Failed;
                    }, error)) {
                    publish(generation, "FAIL: production render-worker window barrier: " + error, true);
                    continue;
                }
            } else {
                transition = handoff_.apply(request, nullptr, error);
            }
#else
            transition = handoff_.apply(request, renderer.get(), error);
#endif
            if (transition == WindowTransition::Superseded) continue;
            if (transition == WindowTransition::Failed) {
                publish(generation, "FAIL: quiescent window handoff: " + error, true);
                continue;
            }
            if (transition == WindowTransition::Suspended) {
                publish(generation, "PAUSED: presentation suspended; renderer/device retained\nGuest NVN readiness: false");
                continue;
            }
#ifdef NXRT_ANDROID_GUEST_PROBE
            const int width = ANativeWindow_getWidth(request.window.get()), height = ANativeWindow_getHeight(request.window.get());
#endif
            const bool initializing = !renderer;
            if (initializing) {
#ifdef NXRT_ANDROID_GUEST_PROBE
                guest = std::make_unique<nvnapp::App>();
                nvnapp::App::Opts options;
                options.width = static_cast<uint32_t>(width);
                options.height = static_cast<uint32_t>(height);
                options.headless = false;
                options.validation = false;
                const bool initialized = guest->init(options);
                if (guest->dev) ++device_creates;
                if (guest->rend) ++renderer_creates;
                if (!initialized) {
                    publish(generation, "FAIL: production guest NVN initialization: " + guest->error, true);
                    continue;
                }
                present_command = guest->make_cmdbuf();
                if (!present_command) {
                    publish(generation, "FAIL: retained guest presentation command buffer", true);
                    continue;
                }
                device = guest->dev.get();
                renderer = guest->rend.get();
#else
                nxrt::gfx::DeviceDesc description;
                description.app_name = "Pokopia NVN asset-free graphics slice";
                description.headless = 0;
                description.validation = 0;
                device = nxrt::gfx::Device::create(description, &error);
                if (device) ++device_creates;
                if (!device) {
                    publish(generation, "FAIL: production Vulkan device: " + error, true);
                    continue;
                }
                nxrt::gfx::RendererDesc rendering;
                rendering.present_mode = nxrt::gfx::PresentMode::Fifo;
                renderer = nxrt::gfx::Renderer::create(*device, rendering, &error);
                if (renderer) ++renderer_creates;
                if (!renderer || !renderer->swapchain_ready()) {
                    publish(generation, "FAIL: production Android swapchain: " + error, true);
                    continue;
                }
#endif
                const auto acknowledged = handoff_.acknowledge_initial(request, *renderer, error);
                if (acknowledged == WindowTransition::Superseded) continue;
                if (acknowledged != WindowTransition::Ready) {
                    publish(generation, "FAIL: initial backend acknowledgement: " + error, true);
                    continue;
                }
            }
            if (!mailbox_.current(request) || !mailbox_.status().ready) continue;
            nxrt::lifecycle::set_suspended(false);
#ifdef NXRT_ANDROID_GUEST_PROBE
            if (!(initializing ? nxrt::android_gfx::check_guest_nvn(*guest, &error) :
                                 nxrt::android_gfx::check_guest_present(*guest, *present_command, &error))) {
                publish(generation, "FAIL: production guest NVN replay: " + error, true);
                continue;
            }
#else
            (void)initializing;
            if (!nxrt::android_gfx::check_nvn_presentation(*device, *renderer, &error)) {
                publish(generation, "FAIL: production NVN presentation slice: " + error, true);
                continue;
            }
#endif
            const auto& features = device->features();
            const auto memory = memory_sampler_.sample("owned-synthetic-present",
#ifdef NXRT_ANDROID_GUEST_PROBE
                                                       device, nxrt::gfx::decoded_texture_memory_stats(),
#else
                                                       device.get(), {},
#endif
                                                       true);
            std::ostringstream report;
            report <<
#ifdef NXRT_ANDROID_GUEST_PROBE
                   "PASS: ANDROID_GUEST_NVN_REPLAY generation="
#else
                   "PASS: ANDROID_NVN_PRESENT_SLICE generation="
#endif
                   << generation
                   << "\nGPU: " << device->gpu().name
                   << "\nSwapchain: " << renderer->extent().width << 'x' << renderer->extent().height
                   << " successful_presents=" << renderer->stats().presents_succeeded
                   << "\nDevice_creates=" << device_creates << " Renderer_creates=" << renderer_creates
                   << " Swapchain_creates=" << renderer->stats().swapchain_creates
#ifdef NXRT_ANDROID_GUEST_PROBE
                   << "\nActual NVN entrypoints/replay/clear/readback: exact"
                   << "\nRepeated GPU buffer copy/clear/writeback and event atomics: exact"
#else
                   << "\nProduction NVN masked clear, scissor, flip and readback: exact"
#endif
                   << "\nASTC=" << features.astc_ldr << " BC=" << features.bc
                   << " int64=" << features.shader_int64 << " geometry=" << features.geometry_shader
                   << "\ninterlock=" << features.fragment_shader_interlock
                   << " external_host_memory=" << features.external_memory_host
                   << '\n' << nxrt::telemetry::format_memory_snapshot(memory)
#ifdef NXRT_ANDROID_GUEST_PROBE
                   << "\nGame shaders/NVN2/game graphics boot: unverified"
#else
                   << "\nGuest NVN entrypoints/replay/game shader cache: not linked"
#endif
                   << "\nGuest NVN readiness: false";
            publish(generation, report.str());
        }
#ifdef NXRT_ANDROID_GUEST_PROBE
        present_command.reset();
        guest.reset();
#else
        renderer.reset();
        device.reset();
#endif
        std::string error;
        nxrt::android_gfx::detach_window(&error);
        nxrt::lifecycle::set_suspended(false);
    }

    std::mutex mutex_;
    std::condition_variable changed_;
    nxrt::external::WindowMailbox mailbox_;
    nxrt::external::SurfaceHandoff handoff_{mailbox_};
    uint64_t owner_ = mailbox_.claim();
    nxrt::external::NativeWindow requested_;
    nxrt::telemetry::MemorySampler memory_sampler_;
    bool active_ = false, stop_ = false;
    uint64_t generation_ = 0;
    std::string status_ = "WAITING: Android native surface\nGuest NVN readiness: false";
    std::thread worker_;
};

Controller& controller() {
    static Controller instance;
    return instance;
}
}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_org_pokopia_graphics_MainActivity_configureStorage(JNIEnv* env, jclass, jstring directory) {
    const char* text = env->GetStringUTFChars(directory, nullptr);
    if (!text) return;  // JVM has raised an allocation exception.
    const std::string path(text);
    env->ReleaseStringUTFChars(directory, text);
    nxrt::config_set("nvn", "shader_cache", path.c_str());
    nxrt::config_set("nvn", "pipeline_cache", (path + "/synthetic-pipelines.bin").c_str());
    nxrt::config_set("nvn", "pool_import", "off");
}

extern "C" JNIEXPORT void JNICALL
Java_org_pokopia_graphics_MainActivity_publishSurface(JNIEnv* env, jclass, jobject surface) {
    try {
        auto window = nxrt::external::take_native_window(surface ? ANativeWindow_fromSurface(env, surface) : nullptr);
        if (surface && !window) {
            controller().surface({});
            throw std::runtime_error("ANativeWindow_fromSurface returned null");
        }
        controller().surface(std::move(window));
    } catch (const std::exception& error) {
        __android_log_print(ANDROID_LOG_ERROR, tag, "FAIL: window publication: %s", error.what());
        if (!env->ExceptionCheck()) {
            const auto type = env->FindClass("java/lang/IllegalStateException");
            if (type) env->ThrowNew(type, error.what());
        }
    }
}

extern "C" JNIEXPORT void JNICALL
Java_org_pokopia_graphics_MainActivity_publishActive(JNIEnv*, jclass, jboolean active) {
    controller().active(active == JNI_TRUE);
}

extern "C" JNIEXPORT jstring JNICALL
Java_org_pokopia_graphics_MainActivity_pollStatus(JNIEnv* env, jclass) {
    return env->NewStringUTF(controller().status().c_str());
}
