/*
 * Ladybird's sound on Banana OS: the AudioServer's one platform stream (the tabs' sound, mixed) goes to the system's
 * sound queue (banana_play), as 16-bit stereo PCM.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Atomic.h>
#include <AK/AtomicRefCounted.h>
#include <AK/FixedArray.h>
#include <AK/Math.h>
#include <AK/Queue.h>
#include <AK/Time.h>
#include <AK/Variant.h>
#include <AudioServer/PlatformAudio.h>
#include <LibAudio/ChannelMap.h>
#include <LibAudio/SampleSpecification.h>
#include <LibCore/ThreadedPromise.h>
#include <AK/Mutex.h>
#include <LibThreading/Thread.h>
#include <unistd.h>

extern "C" {
#include <banana.h>
}

namespace Audio {

static constexpr u32 banana_sample_rate = 48000;
static constexpr u32 banana_channels = 2;
// (each piece asked of the mixer: 20 ms)
static constexpr u32 piece_frames = banana_sample_rate / 50;

namespace {

struct TaskResume {
    NonnullRefPtr<Core::ThreadedPromise<void>> promise;
};
struct TaskDrain {
    NonnullRefPtr<Core::ThreadedPromise<void>> promise;
};
struct TaskDiscard {
    NonnullRefPtr<Core::ThreadedPromise<void>> promise;
};
using Task = Variant<TaskResume, TaskDrain, TaskDiscard>;

enum class Mode : u8 {
    Playing,
    Suspended,
    // (the mixer had nothing: it says when it has, notify_data_available)
    Underrun,
};

struct State : public AtomicRefCounted<State> {
    PlaybackStream::AudioDataRequestCallback callback;
    u32 target_latency_ms { 60 };
    Atomic<Mode> mode { Mode::Suspended };
    Atomic<bool> exit_requested { false };
    // (the volume, in thousandths)
    Atomic<u32> volume { 1000 };
    Mutex mutex;
    Queue<Task> tasks;

    void run();
};

void State::run()
{
    auto samples = FixedArray<float>::must_create_but_fixme_should_propagate_errors(piece_frames * banana_channels);
    auto pcm = FixedArray<i16>::must_create_but_fixme_should_propagate_errors(piece_frames * banana_channels);

    while (!exit_requested.load()) {
        for (;;) {
            Optional<Task> task;
            {
                MutexLocker locker(mutex);
                if (!tasks.is_empty())
                    task = tasks.dequeue();
            }
            if (!task.has_value())
                break;
            task->visit(
                [&](TaskResume& resume) {
                    mode.store(Mode::Playing);
                    resume.promise->resolve();
                },
                [&](TaskDrain& drain) {
                    // (what is queued plays to its end)
                    while (banana_audio_queued_ms() > 0 && !exit_requested.load())
                        usleep(5000);
                    mode.store(Mode::Suspended);
                    drain.promise->resolve();
                },
                [&](TaskDiscard& discard) {
                    banana_audio_stop();
                    mode.store(Mode::Suspended);
                    discard.promise->resolve();
                });
        }

        if (mode.load() != Mode::Playing) {
            usleep(5000);
            continue;
        }
        auto queued_ms = banana_audio_queued_ms();
        if (queued_ms >= target_latency_ms) {
            usleep(min(10u, queued_ms - target_latency_ms + 2) * 1000);
            continue;
        }

        auto starts_at = MonotonicTime::now() + AK::Duration::from_milliseconds(queued_ms);
        auto written = callback(samples.span(), starts_at);
        if (written.is_empty()) {
            mode.store(Mode::Underrun);
            continue;
        }
        float scale = static_cast<float>(volume.load()) / 1000.0f * 32767.0f;
        for (size_t i = 0; i < written.size(); ++i)
            pcm[i] = static_cast<i16>(clamp(written[i] * scale, -32768.0f, 32767.0f));
        if (banana_play(pcm.data(), written.size() * sizeof(i16), banana_sample_rate, banana_channels, 16) < 0) {
            // (no sound card: what would play is dropped, at the pace it would play)
            usleep(written.size() / banana_channels * 1000 / banana_sample_rate * 1000);
        }
    }
}

class PlaybackStreamBanana final : public PlaybackStream {
public:
    explicit PlaybackStreamBanana(NonnullRefPtr<State> state)
        : m_state(move(state))
    {
    }

    virtual ~PlaybackStreamBanana() override
    {
        m_state->exit_requested.store(true);
    }

    virtual SampleSpecification sample_specification() const override
    {
        return SampleSpecification { banana_sample_rate, ChannelMap::stereo() };
    }

    virtual StringView name() const override { return "Banana OS sound"sv; }

    virtual NonnullRefPtr<Core::ThreadedPromise<void>> resume() override
    {
        auto promise = Core::ThreadedPromise<void>::create();
        enqueue(TaskResume { promise });
        return promise;
    }

    virtual NonnullRefPtr<Core::ThreadedPromise<void>> drain_buffer_and_suspend() override
    {
        auto promise = Core::ThreadedPromise<void>::create();
        enqueue(TaskDrain { promise });
        return promise;
    }

    virtual NonnullRefPtr<Core::ThreadedPromise<void>> discard_buffer_and_suspend() override
    {
        auto promise = Core::ThreadedPromise<void>::create();
        enqueue(TaskDiscard { promise });
        return promise;
    }

    virtual void notify_data_available() override
    {
        auto underrun = Mode::Underrun;
        (void)m_state->mode.compare_exchange_strong(underrun, Mode::Playing);
    }

    virtual NonnullRefPtr<Core::ThreadedPromise<void>> set_volume(double volume) override
    {
        m_state->volume.store(static_cast<u32>(clamp(volume, 0.0, 1.0) * 1000.0 + 0.5));
        auto promise = Core::ThreadedPromise<void>::create();
        promise->resolve();
        return promise;
    }

    // (the system's sound does not go away)
    virtual void set_on_output_lost(Function<void()>) override { }

private:
    void enqueue(Task task)
    {
        MutexLocker locker(m_state->mutex);
        m_state->tasks.enqueue(move(task));
    }

    NonnullRefPtr<State> m_state;
};

}

NonnullRefPtr<PlaybackStream::CreatePromise> create_platform_playback_stream(OutputState initial_output_state, u32 target_latency_ms, PlaybackStream::AudioDataRequestCallback callback)
{
    auto promise = PlaybackStream::CreatePromise::construct();
    auto state = make_ref_counted<State>();
    state->callback = move(callback);
    state->target_latency_ms = clamp(target_latency_ms, 30u, 250u);
    state->mode.store(initial_output_state == OutputState::Playing ? Mode::Playing : Mode::Suspended);

    auto thread = Threading::Thread::construct("Banana sound"sv, [state] {
        state->run();
        return static_cast<intptr_t>(0);
    });
    thread->start();
    thread->detach();

    promise->resolve(adopt_ref(*new PlaybackStreamBanana(move(state))));
    return promise;
}

}
