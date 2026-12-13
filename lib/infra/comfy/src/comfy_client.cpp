/** @file comfy_client.cpp One picture request's stages — its own bounds, the turn, the template, the submission, the
    poll, the download, the file — and the cancel a job that is given up gets at ComfyUI */

#include "comfy/comfy_client.hpp"

#include "comfy_files.hpp"
#include "job_api.hpp"
#include "job_gate.hpp"
#include "workflow.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>

#include <chrono>
#include <cstdint>
#include <exception>
#include <expected>
#include <fmt/format.h>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::comfy {

namespace tasks = aw::tpl::threading::tasks;

namespace {

/* How often a submitted job is asked for its history: a 1024×1024 picture is tens of seconds, and a second costs
   the husband at most a second. */
inline constexpr std::chrono::milliseconds kPollInterval{1000};

[[nodiscard]] std::int64_t elapsed_ms(std::chrono::steady_clock::time_point started,
                                      std::chrono::steady_clock::time_point now) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(now - started).count();
}

/* The request's own bounds, checked before the queue: nothing about an over-long prompt improves by waiting. Names
   the rule, never the text. */
[[nodiscard]] std::string check_request(const core::image::ImageGenerationRequest& request) {
    if (!check_template_name(request.workflow)) return "the request names no template this client can read";
    if (count_code_points(request.prompt) > kMaxPromptChars) {
        return fmt::format("the prompt is over the {}-character bound", kMaxPromptChars);
    }
    if (count_code_points(request.negative_prompt) > kMaxPromptChars) {
        return fmt::format("the negative prompt is over the {}-character bound", kMaxPromptChars);
    }
    return {};
}

/* A failure logged once, in the client's own vocabulary, and answered with its code. */
[[nodiscard]] std::unexpected<core::Error> fail(core::ErrorCode code, std::string what, const core::TraceId& trace) {
    tel::Error("comfy: job failed trace_id={} code={}: {}", trace, core::Error{code, what}.code_name(), what);
    return std::unexpected(core::Error{code, std::move(what), trace});
}

[[nodiscard]] bool is_success(const http::HttpResponse& response) {
    return response.status >= 200 && response.status < 300;
}

/* What an answer that did not arrive or was not a 2xx is called in a log line: a status or a code, never a body. */
[[nodiscard]] std::string why_unanswered(const std::expected<http::HttpResponse, core::Error>& answer) {
    return answer ? fmt::format("HTTP {}", answer->status) : std::string{answer.error().code_name()};
}

} // namespace

seed_fn make_random_seed_fn() {
    auto engine = std::make_shared<std::mt19937_64>(std::random_device{}());
    auto mutex = std::make_shared<std::mutex>();
    return [engine = std::move(engine), mutex = std::move(mutex)] {
        std::scoped_lock lock(*mutex);
        return (*engine)();
    };
}

ComfyClient::ComfyClient(std::shared_ptr<http::IHttpTransport> transport, ComfyClientOptions options,
                         std::shared_ptr<core::ITelemetry> telemetry, steady_clock_fn clock, sleep_fn sleep,
                         seed_fn seed)
    : transport_(std::move(transport)),
      options_(std::move(options)),
      telemetry_(std::move(telemetry)),
      clock_(std::move(clock)),
      sleep_(std::move(sleep)),
      seed_(std::move(seed)),
      gate_(std::make_unique<JobGate>(telemetry_, clock_, sleep_)),
      worker_(1) {}

ComfyClient::~ComfyClient() = default;

tasks::Task<std::expected<http::HttpResponse, core::Error>>
ComfyClient::call(Verb verb, std::string url, std::string body, std::string content_type,
                  std::chrono::milliseconds timeout, std::size_t max_body_bytes, core::TraceId trace) {
    http::HttpRequest request{.url = std::move(url),
                              .body = std::move(body),
                              .content_type = std::move(content_type),
                              .headers = {},
                              .connect_timeout = options_.connect_timeout,
                              .total_timeout = timeout,
                              .trace_id = std::move(trace),
                              .max_body_bytes = max_body_bytes};
    co_return co_await worker_.run([this, verb, request = std::move(request)]() mutable {
        return verb == Verb::post ? transport_->post(std::move(request)) : transport_->get(std::move(request));
    });
}

tasks::Task<std::expected<core::image::ImageGenerationResponse, core::Error>>
ComfyClient::generate(core::image::ImageGenerationRequest request, aw::tpl::threading::CancellationToken cancel) {
    const auto started = clock_();
    const auto trace = request.trace_id;
    std::expected<core::image::ImageGenerationResponse, core::Error> result =
        std::unexpected(core::Error{core::ErrorCode::comfy_job_fail, "the request did not run", trace});
    auto state = std::make_shared<JobState>();
    std::exception_ptr pending;
    try {
        /* The request's own bounds, before the queue. The turn comes next, and its lease dies with the branch that
           took it — on every exit of the job, a thrown one included. */
        if (auto error = check_request(request); !error.empty()) {
            result = fail(core::ErrorCode::comfy_job_fail, std::move(error), trace);
        } else {
            auto lease = co_await gate_->acquire(request.chat_id, started + kJobDeadline, trace, cancel);
            if (!lease)
                result = std::unexpected(std::move(lease.error()));
            else
                result = co_await produce(std::move(request), state, started, cancel);
        }
    } catch (...) {
        /* An await cannot live in a handler, so the job is given up below, once the exception is parked. */
        pending = std::current_exception();
    }
    if (pending) {
        /* A shutdown, most likely: a job ComfyUI still holds must not go on occupying the card behind it. */
        if (state->submitted && !state->finished) co_await abandon(state->prompt_id, trace);
        std::rethrow_exception(pending);
    }
    telemetry_->image_generation(
        core::image_generation_status(result ? core::ErrorCode::success : result.error().code));
    telemetry_->observe_image_job(std::chrono::duration<double>(clock_() - started));
    co_return result;
}

tasks::Task<std::expected<core::image::ImageGenerationResponse, core::Error>>
ComfyClient::produce(core::image::ImageGenerationRequest request, std::shared_ptr<JobState> state,
                     std::chrono::steady_clock::time_point started, aw::tpl::threading::CancellationToken cancel) {
    const auto& trace = request.trace_id;
    const auto& name = request.workflow;

    /* The template is read on the worker, on every request: a new version dropped into the directory is used by the
       next picture without a restart. The worker catches what a call throws and hands the exception to the
       coroutine, so the lambda may throw. */
    // NOLINTNEXTLINE(bugprone-exception-escape) — the worker's catch is the handler for what this throws
    const auto load_template = [this, name] { return read_template(options_.workflow_dir, name); };
    auto text = co_await worker_.run(load_template);
    if (!text) {
        co_return fail(core::ErrorCode::comfy_job_fail,
                       fmt::format("the template '{}' cannot be read: {}", name, text.error().message()), trace);
    }
    /* A request that carries its seed does not make the client draw one: value_or would draw regardless. */
    const PromptFill fill{request.prompt, request.negative_prompt, request.seed ? *request.seed : seed_()};
    auto workflow = build_workflow(*text, fill);
    if (!workflow) {
        co_return fail(core::ErrorCode::comfy_job_fail,
                       fmt::format("the template '{}' is refused: {}", name, workflow.error()), trace);
    }
    tel::Debug("comfy: template admitted trace_id={} workflow={} nodes={}", trace, name, workflow->graph.size());

    auto answer = co_await call(Verb::post, options_.endpoint + "/prompt", submission_body(workflow->graph),
                                "application/json", options_.submit_timeout, http::kMaxResponseBodyBytes, trace);
    if (!answer) {
        co_return fail(core::ErrorCode::comfy_job_fail,
                       fmt::format("ComfyUI could not be reached for the submission: {}", answer.error().message),
                       trace);
    }
    if (!is_success(*answer)) {
        co_return fail(core::ErrorCode::comfy_job_fail,
                       fmt::format("ComfyUI refused the submission: HTTP {}", answer->status), trace);
    }
    auto submission = parse_submission(answer->body);
    if (!submission) co_return fail(submission.error().code, std::move(submission.error().message), trace);
    state->prompt_id = std::move(submission->prompt_id);
    state->submitted = true;
    tel::Debug("comfy: job submitted trace_id={} prompt_id={} number={} elapsed_ms={}", trace, state->prompt_id,
               submission->number, elapsed_ms(started, clock_()));

    /* The poll: an ask ComfyUI does not answer is asked again — a server that is rendering is slow to answer its
       own API, and one failed ask is not a failed job. Only the deadline ends the asking. */
    const auto history_url = options_.endpoint + "/history/" + state->prompt_id;
    JobProgress progress;
    while (true) {
        auto history =
            co_await call(Verb::get, history_url, {}, {}, options_.poll_timeout, http::kMaxResponseBodyBytes, trace);
        if (!history || !is_success(*history)) {
            tel::Debug("comfy: poll unanswered trace_id={} prompt_id={} {} — asking again", trace, state->prompt_id,
                       why_unanswered(history));
        } else {
            auto read = parse_history(history->body, state->prompt_id, workflow->saver);
            if (!read) co_return fail(read.error().code, std::move(read.error().message), trace);
            if (read->outcome != JobOutcome::queued) {
                progress = std::move(*read);
                break;
            }
        }
        co_await sleep_(kPollInterval, cancel);
        if (clock_() - started >= kJobDeadline) {
            tel::Warn("comfy: job timed out trace_id={} prompt_id={} — cancelled and purged at ComfyUI, and nothing "
                      "is retried",
                      trace, state->prompt_id);
            co_await abandon(state->prompt_id, trace);
            co_return fail(core::ErrorCode::external_timeout,
                           fmt::format("ComfyUI did not finish the job within {} minutes",
                                       std::chrono::duration_cast<std::chrono::minutes>(kJobDeadline).count()),
                           trace);
        }
    }
    /* ComfyUI is done with the job, whichever way it went: there is nothing left to give up. */
    state->finished = true;
    if (progress.outcome == JobOutcome::failed) {
        co_return fail(core::ErrorCode::comfy_job_fail, "ComfyUI reported the job failed", trace);
    }
    tel::Debug("comfy: job finished trace_id={} prompt_id={} elapsed_ms={}", trace, state->prompt_id,
               elapsed_ms(started, clock_()));

    if (clock_() - started >= kJobDeadline) {
        co_return fail(core::ErrorCode::external_timeout,
                       "the job finished after its deadline; its picture was not taken", trace);
    }
    auto file = co_await call(Verb::get, options_.endpoint + "/view" + view_query(progress.output), {}, {},
                              options_.download_timeout, kMaxImageBytes, trace);
    if (!file) {
        co_return fail(core::ErrorCode::comfy_output_invalid,
                       fmt::format("the output could not be downloaded: {}", file.error().message), trace);
    }
    if (!is_success(*file)) {
        co_return fail(core::ErrorCode::comfy_output_invalid,
                       fmt::format("the output could not be downloaded: HTTP {}", file->status), trace);
    }
    auto size = check_picture(file->body);
    if (!size) co_return fail(core::ErrorCode::comfy_output_invalid, std::move(size.error().message), trace);

    /* The bytes stay in this frame while the worker writes them: the coroutine is suspended, so the reference is
       alive for exactly as long as the write. */
    const std::string& bytes = file->body;
    const auto file_name = fmt::format("photo_{}.png", trace);
    // NOLINTNEXTLINE(bugprone-exception-escape) — the worker's catch is the handler for what this throws
    const auto write = [this, &bytes, file_name] { return write_picture(options_.output_dir, file_name, bytes); };
    auto written = co_await worker_.run(write);
    if (!written) {
        co_return fail(
            core::ErrorCode::comfy_job_fail,
            fmt::format("the picture could not be written under image.output_dir: {}", written.error().message()),
            trace);
    }
    if (written->tightened) {
        tel::Warn("comfy: the output directory was open to others and is now owner-only path='{}'",
                  options_.output_dir);
    }
    tel::Debug("comfy: picture taken trace_id={} prompt_id={} bytes={} width={} height={} elapsed_ms={}", trace,
               state->prompt_id, bytes.size(), size->width, size->height, elapsed_ms(started, clock_()));
    co_return core::image::ImageGenerationResponse{.path = written->path.string(), .bytes = std::move(file->body)};
}

tasks::Task<void> ComfyClient::abandon(std::string prompt_id, core::TraceId trace) {
    tel::Debug("comfy: giving the job up trace_id={} prompt_id={}", trace, prompt_id);
    /* The pending queue first, so the job is not started once our back is turned; the interrupt is for a job that is
       already running. */
    co_await give_up(Verb::post, options_.endpoint + "/queue", abandon_queue_body(prompt_id), "queue", trace);
    co_await give_up(Verb::post, options_.endpoint + "/interrupt", abandon_interrupt_body(prompt_id), "interrupt",
                     trace);
}

tasks::Task<void> ComfyClient::give_up(Verb verb, std::string url, std::string body, std::string step,
                                       core::TraceId trace) {
    auto answer = co_await call(verb, std::move(url), std::move(body), "application/json", options_.control_timeout,
                                http::kMaxResponseBodyBytes, trace);
    if (!answer || !is_success(*answer)) {
        tel::Warn("comfy: could not give the job up trace_id={} step={} {} — it may still run at ComfyUI", trace, step,
                  why_unanswered(answer));
    }
}

} // namespace aw::smlq_sfw::infra::comfy
