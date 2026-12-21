/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <AK/HashMap.h>
#include <AK/NonnullOwnPtr.h>
#include <AudioServer/PulseAudioWrappers.h>
#include <AudioServer/SystemAudioCapture.h>
#include <LibAudio/ChannelMap.h>
#include <LibAudio/RecordStream.h>

#include <pulse/rtclock.h>
#include <unistd.h>

namespace Audio {

namespace {

// What every program plays, other than Ladybird, mixed: each of their playback streams is recorded on its own, which
// leaves out Ladybird's, and the recordings are added up on a clock of this process's own.
class PulseAudioSystemCapture final : public RecordStream {
public:
    static ErrorOr<NonnullRefPtr<PulseAudioSystemCapture>> create(SampleSpecification const&, RecordCallback);
    virtual ~PulseAudioSystemCapture() override;

    virtual SampleSpecification const& sample_specification() const override { return m_specification; }

private:
    // How often the recordings are mixed.
    static constexpr auto MIX_INTERVAL = AK::Duration::from_milliseconds(10);
    // How much of a recording waits before it is mixed in, which covers the recordings coming in at their own pace.
    static constexpr auto PRIMED_AMOUNT = AK::Duration::from_milliseconds(30);
    // A recording that has more waiting than this has run ahead of the clock, and loses what is beyond the primed
    // amount.
    static constexpr auto MAXIMUM_WAITING = AK::Duration::from_milliseconds(120);
    // A clock that fell further behind than this, as when the process was stopped, catches up by skipping.
    static constexpr auto MAXIMUM_MIX = AK::Duration::from_milliseconds(100);

    struct Recording {
        AK_ALLOC_WITH_KMALLOC;

        PulseAudioSystemCapture* capture { nullptr };
        u32 sink_input { 0 };
        u32 monitor_source { 0 };
        pa_stream* stream { nullptr };
        // Interleaved samples, waiting to be mixed.
        Vector<float> waiting;
        bool is_primed { false };
        bool has_ended { false };
    };

    PulseAudioSystemCapture(NonnullRefPtr<PulseAudioContext>, SampleSpecification const&, RecordCallback);

    // Everything from here on runs on the main loop's thread, or with the main loop locked.
    void start();
    void refresh();
    void sinks_listed();
    void playback_streams_listed();
    void start_recording(u32 sink_input, u32 monitor_source);
    void stop_recording(Recording&);
    void recording_has_data(Recording&);
    void mix();
    size_t frames_in(AK::Duration) const;
    void track_operation(pa_operation*);
    void operation_done(pa_operation*);

    NonnullRefPtr<PulseAudioContext> m_context;
    SampleSpecification m_specification;
    RecordCallback m_callback;
    Optional<u64> m_listener_id;
    pa_time_event* m_mix_timer { nullptr };

    HashMap<u32, NonnullOwnPtr<Recording>> m_recordings;
    // The operations in flight, which are cancelled with this.
    Vector<pa_operation*> m_operations;
    bool m_is_refreshing { false };
    bool m_refresh_again { false };
    HashMap<u32, u32> m_monitor_source_of_sink;
    HashMap<u32, u32> m_wanted_recordings;

    MonotonicTime m_clock_started_at { MonotonicTime::now() };
    u64 m_frames_mixed { 0 };
    Vector<float> m_mix_buffer;
};

PulseAudioSystemCapture::PulseAudioSystemCapture(NonnullRefPtr<PulseAudioContext> context, SampleSpecification const& specification, RecordCallback callback)
    : m_context(move(context))
    , m_specification(specification)
    , m_callback(move(callback))
{
}

ErrorOr<NonnullRefPtr<PulseAudioSystemCapture>> PulseAudioSystemCapture::create(SampleSpecification const& specification, RecordCallback callback)
{
    auto context = TRY(PulseAudioContext::the());
    auto capture = TRY(adopt_nonnull_ref_or_enomem(new (nothrow) PulseAudioSystemCapture(context, specification, move(callback))));
    auto locker = context->main_loop_locker();
    capture->m_listener_id = TRY(context->add_sink_input_listener([capture = capture.ptr()] { capture->refresh(); }));
    capture->start();
    return capture;
}

PulseAudioSystemCapture::~PulseAudioSystemCapture()
{
    auto locker = m_context->main_loop_locker();
    if (m_listener_id.has_value())
        m_context->remove_sink_input_listener(*m_listener_id);
    for (auto* operation : m_operations) {
        pa_operation_cancel(operation);
        pa_operation_unref(operation);
    }
    m_operations.clear();
    if (m_mix_timer)
        m_context->raw_api()->time_free(exchange(m_mix_timer, nullptr));
    for (auto& [sink_input, recording] : m_recordings)
        stop_recording(*recording);
    m_recordings.clear();
}

void PulseAudioSystemCapture::start()
{
    m_clock_started_at = MonotonicTime::now();
    m_frames_mixed = 0;
    m_mix_timer = pa_context_rttime_new(
        m_context->raw_context(), pa_rtclock_now() + static_cast<pa_usec_t>(MIX_INTERVAL.to_microseconds()), [](pa_mainloop_api*, pa_time_event*, timeval const*, void* user_data) {
            static_cast<PulseAudioSystemCapture*>(user_data)->mix();
        },
        this);
    refresh();
}

size_t PulseAudioSystemCapture::frames_in(AK::Duration duration) const
{
    return static_cast<size_t>(duration.to_microseconds() * m_specification.sample_rate() / 1'000'000);
}

void PulseAudioSystemCapture::track_operation(pa_operation* operation)
{
    if (operation)
        m_operations.append(operation);
}

void PulseAudioSystemCapture::operation_done(pa_operation* operation)
{
    m_operations.remove_first_matching([&](auto* tracked) {
        if (tracked != operation)
            return false;
        pa_operation_unref(tracked);
        return true;
    });
}

// The sinks are listed first, for the monitor source of each, which a playback stream on it is recorded through.
void PulseAudioSystemCapture::refresh()
{
    if (m_is_refreshing) {
        m_refresh_again = true;
        return;
    }
    m_is_refreshing = true;
    m_monitor_source_of_sink.clear();
    m_wanted_recordings.clear();

    struct State {
        PulseAudioSystemCapture* capture;
        pa_operation* operation { nullptr };
    };
    auto* state = new State { this };
    state->operation = pa_context_get_sink_info_list(
        m_context->raw_context(), [](pa_context*, pa_sink_info const* info, int end_of_list, void* user_data) {
            auto* state = static_cast<State*>(user_data);
            if (end_of_list == 0 && info) {
                state->capture->m_monitor_source_of_sink.set(info->index, info->monitor_source);
                return;
            }
            auto* capture = state->capture;
            capture->operation_done(state->operation);
            delete state;
            capture->sinks_listed();
        },
        state);
    if (!state->operation) {
        delete state;
        m_is_refreshing = false;
        return;
    }
    track_operation(state->operation);
}

void PulseAudioSystemCapture::sinks_listed()
{
    struct State {
        PulseAudioSystemCapture* capture;
        pa_operation* operation { nullptr };
    };
    auto* state = new State { this };
    state->operation = pa_context_get_sink_input_info_list(
        m_context->raw_context(), [](pa_context*, pa_sink_input_info const* info, int end_of_list, void* user_data) {
            auto* state = static_cast<State*>(user_data);
            auto* capture = state->capture;
            if (end_of_list == 0 && info) {
                // Ladybird's own playback, which has the call that the screen is shared in among it, is left out.
                auto const* binary = pa_proplist_gets(info->proplist, PA_PROP_APPLICATION_PROCESS_BINARY);
                if (binary && StringView { binary, strlen(binary) }.starts_with("ladybird"sv))
                    return;
                auto const* process_id = pa_proplist_gets(info->proplist, PA_PROP_APPLICATION_PROCESS_ID);
                if (process_id && StringView { process_id, strlen(process_id) }.to_number<pid_t>() == getpid())
                    return;
                if (auto monitor_source = capture->m_monitor_source_of_sink.get(info->sink); monitor_source.has_value())
                    capture->m_wanted_recordings.set(info->index, *monitor_source);
                return;
            }
            capture->operation_done(state->operation);
            delete state;
            capture->playback_streams_listed();
        },
        state);
    if (!state->operation) {
        delete state;
        m_is_refreshing = false;
        return;
    }
    track_operation(state->operation);
}

void PulseAudioSystemCapture::playback_streams_listed()
{
    // A stream that went, or moved to another sink, or whose recording ended, is recorded no longer, or afresh.
    Vector<u32> stopped;
    for (auto& [sink_input, recording] : m_recordings) {
        auto wanted = m_wanted_recordings.get(sink_input);
        if (!wanted.has_value() || *wanted != recording->monitor_source || recording->has_ended)
            stopped.append(sink_input);
    }
    for (auto sink_input : stopped) {
        if (auto recording = m_recordings.take(sink_input); recording.has_value())
            stop_recording(**recording);
    }
    for (auto const& [sink_input, monitor_source] : m_wanted_recordings) {
        if (!m_recordings.contains(sink_input))
            start_recording(sink_input, monitor_source);
    }

    m_is_refreshing = false;
    if (exchange(m_refresh_again, false))
        refresh();
}

void PulseAudioSystemCapture::start_recording(u32 sink_input, u32 monitor_source)
{
    pa_sample_spec sample_specification {
        PA_SAMPLE_FLOAT32LE,
        m_specification.sample_rate(),
        m_specification.channel_map().channel_count(),
    };
    auto channel_map = channel_map_to_pulse_audio_channel_map(m_specification.channel_map());
    if (channel_map.is_error())
        return;
    auto* stream = pa_stream_new(m_context->raw_context(), "Ladybird screen share audio", &sample_specification, &channel_map.value());
    if (!stream)
        return;

    auto recording = make<Recording>();
    recording->capture = this;
    recording->sink_input = sink_input;
    recording->monitor_source = monitor_source;
    recording->stream = stream;

    // Only this playback stream, of what plays through the sink.
    pa_stream_set_monitor_stream(stream, sink_input);
    pa_stream_set_read_callback(
        stream, [](pa_stream*, size_t, void* user_data) {
            auto& recording = *static_cast<Recording*>(user_data);
            recording.capture->recording_has_data(recording);
        },
        recording.ptr());
    pa_stream_set_state_callback(
        stream, [](pa_stream* stream, void* user_data) {
            auto state = pa_stream_get_state(stream);
            if (state != PA_STREAM_FAILED && state != PA_STREAM_TERMINATED)
                return;
            auto& recording = *static_cast<Recording*>(user_data);
            recording.has_ended = true;
            recording.capture->refresh();
        },
        recording.ptr());

    pa_buffer_attr buffer_attributes;
    buffer_attributes.maxlength = static_cast<u32>(-1);
    buffer_attributes.tlength = static_cast<u32>(-1);
    buffer_attributes.prebuf = static_cast<u32>(-1);
    buffer_attributes.minreq = static_cast<u32>(-1);
    buffer_attributes.fragsize = static_cast<u32>(frames_in(MIX_INTERVAL) * m_specification.channel_count() * sizeof(float));
    auto device = ByteString::number(monitor_source);
    auto flags = static_cast<pa_stream_flags_t>(PA_STREAM_DONT_MOVE | PA_STREAM_ADJUST_LATENCY);
    if (pa_stream_connect_record(stream, device.characters(), &buffer_attributes, flags) != 0) {
        pa_stream_set_read_callback(stream, nullptr, nullptr);
        pa_stream_set_state_callback(stream, nullptr, nullptr);
        pa_stream_unref(stream);
        return;
    }
    m_recordings.set(sink_input, move(recording));
}

void PulseAudioSystemCapture::stop_recording(Recording& recording)
{
    if (!recording.stream)
        return;
    pa_stream_set_read_callback(recording.stream, nullptr, nullptr);
    pa_stream_set_state_callback(recording.stream, nullptr, nullptr);
    pa_stream_disconnect(recording.stream);
    pa_stream_unref(recording.stream);
    recording.stream = nullptr;
}

void PulseAudioSystemCapture::recording_has_data(Recording& recording)
{
    auto channel_count = m_specification.channel_count();
    while (true) {
        auto readable_size = pa_stream_readable_size(recording.stream);
        if (readable_size == 0 || readable_size == static_cast<size_t>(-1))
            break;
        void const* data = nullptr;
        size_t length = 0;
        if (pa_stream_peek(recording.stream, &data, &length) != 0 || length == 0)
            break;
        auto sample_count = length / sizeof(float);
        sample_count -= sample_count % channel_count;
        // A hole, as after an overrun, is silence.
        if (data)
            recording.waiting.append(static_cast<float const*>(data), sample_count);
        else
            recording.waiting.resize(recording.waiting.size() + sample_count);
        pa_stream_drop(recording.stream);
    }

    auto maximum_samples = frames_in(MAXIMUM_WAITING) * channel_count;
    if (recording.waiting.size() > maximum_samples) {
        auto kept_samples = frames_in(PRIMED_AMOUNT) * channel_count;
        recording.waiting.remove(0, recording.waiting.size() - kept_samples);
    }
}

void PulseAudioSystemCapture::mix()
{
    auto now = MonotonicTime::now();
    auto channel_count = m_specification.channel_count();
    auto due_frames = static_cast<i64>(frames_in(now - m_clock_started_at)) - static_cast<i64>(m_frames_mixed);
    auto maximum_frames = static_cast<i64>(frames_in(MAXIMUM_MIX));
    if (due_frames > maximum_frames) {
        m_frames_mixed += static_cast<u64>(due_frames - maximum_frames);
        due_frames = maximum_frames;
    }

    if (due_frames > 0) {
        auto frame_count = static_cast<size_t>(due_frames);
        m_mix_buffer.resize(frame_count * channel_count);
        m_mix_buffer.fill(0.0f);
        auto primed_samples = frames_in(PRIMED_AMOUNT) * channel_count;
        for (auto& [sink_input, recording] : m_recordings) {
            if (!recording->is_primed && recording->waiting.size() >= primed_samples)
                recording->is_primed = true;
            if (!recording->is_primed)
                continue;
            auto sample_count = min(recording->waiting.size(), m_mix_buffer.size());
            for (size_t i = 0; i < sample_count; ++i)
                m_mix_buffer[i] += recording->waiting[i];
            recording->waiting.remove(0, sample_count);
            // A recording that ran dry waits to be primed again, rather than coming in in bits.
            if (recording->waiting.is_empty())
                recording->is_primed = false;
        }
        m_frames_mixed += frame_count;

        auto duration = AK::Duration::from_time_units(static_cast<i64>(frame_count), 1, m_specification.sample_rate());
        auto captured_at = now - duration - PRIMED_AMOUNT;
        m_callback(ReadonlyBytes { reinterpret_cast<u8 const*>(m_mix_buffer.data()), m_mix_buffer.size() * sizeof(float) }, m_specification, captured_at);
    }

    if (m_mix_timer)
        pa_context_rttime_restart(m_context->raw_context(), m_mix_timer, pa_rtclock_now() + static_cast<pa_usec_t>(MIX_INTERVAL.to_microseconds()));
}

}

ErrorOr<NonnullRefPtr<RecordStream>> create_system_audio_capture(SampleSpecification const& specification, RecordStream::RecordCallback callback)
{
    auto capture = TRY(PulseAudioSystemCapture::create(specification, move(callback)));
    return NonnullRefPtr<RecordStream> { move(capture) };
}

}
