// SPDX-License-Identifier: GPL-3.0-or-later
// Test-only, manually driven AAudio C API boundary. Never linked into Android.
#pragma once
#include <cstdint>
#include <ctime>
using aaudio_result_t = int32_t;
using aaudio_stream_state_t = int32_t;
using aaudio_data_callback_result_t = int32_t;
constexpr int32_t AAUDIO_OK = 0, AAUDIO_ERROR_DISCONNECTED = -899;
constexpr int32_t AAUDIO_FORMAT_PCM_I16 = 1, AAUDIO_DIRECTION_OUTPUT = 0;
constexpr int32_t AAUDIO_PERFORMANCE_MODE_LOW_LATENCY = 12, AAUDIO_SHARING_MODE_SHARED = 1;
constexpr int32_t AAUDIO_CALLBACK_RESULT_CONTINUE = 0;
constexpr int32_t AAUDIO_STREAM_STATE_OPEN = 2, AAUDIO_STREAM_STATE_STARTING = 3,
                  AAUDIO_STREAM_STATE_STARTED = 4, AAUDIO_STREAM_STATE_PAUSING = 5,
                  AAUDIO_STREAM_STATE_PAUSED = 6, AAUDIO_STREAM_STATE_DISCONNECTED = 13;
struct AAudioStream;
using DataCallback = aaudio_data_callback_result_t (*)(AAudioStream*, void*, void*, int32_t);
using ErrorCallback = void (*)(AAudioStream*, void*, aaudio_result_t);
struct AAudioStreamBuilder {
    int32_t rate = 0, channels = 0, format = 0;
    DataCallback data = nullptr;
    ErrorCallback error = nullptr;
    void* data_context = nullptr;
    void* error_context = nullptr;
};
struct AAudioStream : AAudioStreamBuilder {
    int32_t state = AAUDIO_STREAM_STATE_OPEN, buffer_size = 192, xruns = 0;
    int64_t written = 0, read = 0;
};
namespace fake_aaudio {
inline AAudioStream* stream = nullptr;
inline int32_t forced_format = 0, forced_rate = 0, forced_channels = 0;
inline bool fail_open = false, fail_start = false, fail_pause = false, callback_on_close = false;
inline uint32_t close_count = 0;
}
inline aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder** out) { *out = new AAudioStreamBuilder; return AAUDIO_OK; }
inline void AAudioStreamBuilder_setDirection(AAudioStreamBuilder*, int32_t) {}
inline void AAudioStreamBuilder_setFormat(AAudioStreamBuilder* b, int32_t v) { b->format = v; }
inline void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder* b, int32_t v) { b->rate = v; }
inline void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder* b, int32_t v) { b->channels = v; }
inline void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder*, int32_t) {}
inline void AAudioStreamBuilder_setSharingMode(AAudioStreamBuilder*, int32_t) {}
inline void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder* b, DataCallback f, void* c) { b->data = f; b->data_context = c; }
inline void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder* b, ErrorCallback f, void* c) { b->error = f; b->error_context = c; }
inline aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder* b, AAudioStream** out) {
    using namespace fake_aaudio;
    if (fail_open) { *out = nullptr; return AAUDIO_ERROR_DISCONNECTED; }
    *out = new AAudioStream;
    static_cast<AAudioStreamBuilder&>(**out) = *b;
    if (forced_format) (*out)->format = forced_format;
    if (forced_rate) (*out)->rate = forced_rate;
    if (forced_channels) (*out)->channels = forced_channels;
    stream = *out;
    return AAUDIO_OK;
}
inline aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder* b) { delete b; return AAUDIO_OK; }
inline aaudio_result_t AAudioStream_requestStart(AAudioStream* s) {
    if (fake_aaudio::fail_start) return AAUDIO_ERROR_DISCONNECTED;
    s->state = AAUDIO_STREAM_STATE_STARTED;
    return AAUDIO_OK;
}
inline aaudio_result_t AAudioStream_requestPause(AAudioStream* s) {
    if (fake_aaudio::fail_pause) return AAUDIO_ERROR_DISCONNECTED;
    s->state = AAUDIO_STREAM_STATE_PAUSED;
    return AAUDIO_OK;
}
inline aaudio_result_t AAudioStream_requestStop(AAudioStream* s) { s->state = AAUDIO_STREAM_STATE_PAUSED; return AAUDIO_OK; }
inline aaudio_result_t AAudioStream_close(AAudioStream* s) {
    if (fake_aaudio::callback_on_close) {
        int16_t output[12]{};
        s->data(s, s->data_context, output, 2);
        s->error(s, s->error_context, AAUDIO_ERROR_DISCONNECTED);
    }
    delete s;
    fake_aaudio::stream = nullptr;
    ++fake_aaudio::close_count;
    return AAUDIO_OK;
}
inline aaudio_stream_state_t AAudioStream_getState(AAudioStream* s) { return s->state; }
inline aaudio_result_t AAudioStream_waitForStateChange(AAudioStream* s, aaudio_stream_state_t, aaudio_stream_state_t* out, int64_t) {
    *out = s->state;
    return AAUDIO_OK;
}
inline int32_t AAudioStream_getFormat(AAudioStream* s) { return s->format; }
inline int32_t AAudioStream_getSampleRate(AAudioStream* s) { return s->rate; }
inline int32_t AAudioStream_getChannelCount(AAudioStream* s) { return s->channels; }
inline int32_t AAudioStream_getFramesPerBurst(AAudioStream*) { return 96; }
inline int32_t AAudioStream_setBufferSizeInFrames(AAudioStream* s, int32_t v) { s->buffer_size = v; return v; }
inline int32_t AAudioStream_getBufferSizeInFrames(AAudioStream* s) { return s->buffer_size; }
inline int32_t AAudioStream_getXRunCount(AAudioStream* s) { return s->xruns; }
inline int64_t AAudioStream_getFramesWritten(AAudioStream* s) { return s->written; }
inline int64_t AAudioStream_getFramesRead(AAudioStream* s) { return s->read; }
inline aaudio_result_t AAudioStream_getTimestamp(AAudioStream* s, clockid_t, int64_t* frame, int64_t* ns) {
    *frame = s->read; *ns = 123456789; return AAUDIO_OK;
}
