/** @file comfy_client.hpp ComfyClient — the ComfyUI job client behind core::image::IImageGenerator, and the bounds
    every job is held to */

#ifndef INFRA_COMFY_COMFY_CLIENT_HPP
#define INFRA_COMFY_COMFY_CLIENT_HPP

/* The image service behind core::image::IImageGenerator: a versioned workflow template is read from the configured
   directory, filled with the request's prompt and seed and checked against an allowlist of nodes and inputs, the job
   is submitted to ComfyUI, polled and its one output downloaded, checked and written. It owns the HTTP transport
   handle and the thread it runs on; the composition root is the only place that names it. */

#include "core/image/iimage_generator.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "http/http_transport.hpp"
#include "http/http_worker.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>

namespace aw::smlq_sfw::infra::comfy {

namespace tasks = aw::tpl::threading::tasks;

/* The bounds of one job (docs/LLM.md § Drawing: the image generator). They are the client's own numbers, not
   settings: they keep one picture request from occupying the card. */

/* A job's whole time, from the request to the picture — its wait for a turn included. Past it the job is cancelled
   and purged at ComfyUI and answered `external_timeout`. */
inline constexpr std::chrono::milliseconds kJobDeadline{std::chrono::minutes{10}};
/* At most one job runs at a time, and at most this many are started inside the hour before one; a request past either
   waits for its turn, and only the deadline above ends a wait. */
inline constexpr std::size_t kJobsPerHour = 4;
inline constexpr std::chrono::minutes kJobsPerHourWindow{60};
/* The pixel ceiling: every width and height a template writes is at most this many pixels, and so is the picture
   ComfyUI hands back. A side under kMinImageSide is a typo rather than a picture. */
inline constexpr std::uint32_t kMaxImageSide = 1024;
inline constexpr std::uint32_t kMinImageSide = 64;
/* The most one downloaded picture may weigh: the same 20 MiB as `media.max_image_bytes`, the largest image this
   process holds. A 1024×1024 PNG is one to three MiB. */
inline constexpr std::size_t kMaxImageBytes = std::size_t{20} << 20U;
/* The most a prompt or a negative prompt may hold, in code points: the character specification plus a scene is a few
   hundred, and a text encoder reads a bounded window anyway. */
inline constexpr std::size_t kMaxPromptChars = 2000;

struct ComfyClientOptions {
    /* Base URL, no trailing slash: "http://comfyui:8188". */
    std::string endpoint;
    /* The directory the versioned templates are read from: `<workflow_dir>/<name>.json`. */
    std::string workflow_dir;
    /* The directory a finished picture is written to, made owner-only on first use. */
    std::string output_dir;
    std::chrono::milliseconds connect_timeout{2000};
    /* Submitting validates the graph, which reads no model: half a minute is a server in trouble. */
    std::chrono::milliseconds submit_timeout{30000};
    /* One poll of the job's history. A poll that fails is asked again, so this bounds one ask and not the job. */
    std::chrono::milliseconds poll_timeout{10000};
    /* One download, bounded by kMaxImageBytes. */
    std::chrono::milliseconds download_timeout{60000};
    /* The two calls that give up a job: the queue delete and the interrupt. */
    std::chrono::milliseconds control_timeout{5000};
};

/* The client's clock, for the deadline, the hourly window and the latency histogram — the composition root passes the
   real steady clock, a test its own. */
using steady_clock_fn = http::steady_clock_fn;
/* The sleeper a wait goes through. Production is aw::tpl's async_sleep; a test answers at once and moves its clock. */
using sleep_fn = std::function<tasks::Task<void>(std::chrono::milliseconds, aw::tpl::threading::CancellationToken)>;
/* A seed for a request that carries none: one 64-bit draw. A test counts; production is make_random_seed_fn(). */
using seed_fn = std::function<std::uint64_t()>;

/* The production seed function: one engine shared by every job of the client, behind a mutex because
   std::mt19937_64 is not thread-safe. The composition root is the only caller. */
[[nodiscard]] seed_fn make_random_seed_fn();

/* src/job_gate.hpp's gate, named here because a member holds it: the caller never sees the type, and a unique_ptr
   needs no complete definition in this header. */
class JobGate;

class ComfyClient final : public core::image::IImageGenerator {
public:
    /* `transport` is used from the worker's thread only. One worker thread is the client's whole concurrency — a job
       is polled in order and the second job waits at the gate — so nothing of this client ever needs a second. */
    ComfyClient(std::shared_ptr<http::IHttpTransport> transport, ComfyClientOptions options,
                std::shared_ptr<core::ITelemetry> telemetry, steady_clock_fn clock, sleep_fn sleep, seed_fn seed);
    ~ComfyClient() override; /* defined in the source, where the gate is a complete type */

    [[nodiscard]] tasks::Task<std::expected<core::image::ImageGenerationResponse, core::Error>>
    generate(core::image::ImageGenerationRequest request, aw::tpl::threading::CancellationToken cancel) override;

private:
    /* What a job is known by at ComfyUI once it is submitted — and whether it is still there. The state lives outside
       the coroutine that submits it, so a shutdown that unwinds that coroutine can still give the job up. */
    struct JobState {
        std::string prompt_id;
        bool submitted = false;
        bool finished = false;
    };
    enum class Verb : std::uint8_t { post, get };

    /* The request's bounds, the turn, and the stages from the template to the written file. */
    [[nodiscard]] tasks::Task<std::expected<core::image::ImageGenerationResponse, core::Error>>
    produce(core::image::ImageGenerationRequest request, std::shared_ptr<JobState> state,
            std::chrono::steady_clock::time_point started, aw::tpl::threading::CancellationToken cancel);
    /* One blocking call on the worker thread; the coroutine is suspended, not the pool. */
    [[nodiscard]] tasks::Task<std::expected<http::HttpResponse, core::Error>>
    call(Verb verb, std::string url, std::string body, std::string content_type, std::chrono::milliseconds timeout,
         std::size_t max_body_bytes, core::TraceId trace);
    /* Drops a job ComfyUI still holds from its queue and stops it if it runs: best effort, each step one Warn when it
       fails. */
    [[nodiscard]] tasks::Task<void> abandon(std::string prompt_id, core::TraceId trace);
    [[nodiscard]] tasks::Task<void> give_up(Verb verb, std::string url, std::string body, std::string step,
                                            core::TraceId trace);

    std::shared_ptr<http::IHttpTransport> transport_;
    ComfyClientOptions options_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    steady_clock_fn clock_;
    sleep_fn sleep_;
    seed_fn seed_;
    std::unique_ptr<JobGate> gate_;
    /* Declared last: its destructor joins the thread, so every call still running finishes first. */
    http::HttpWorker worker_;
};

} // namespace aw::smlq_sfw::infra::comfy

#endif // INFRA_COMFY_COMFY_CLIENT_HPP
