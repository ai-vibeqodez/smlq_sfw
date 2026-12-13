/** @file comfy_fake.hpp ScriptedTransport, StepClock, Recorder, ScratchDirs and the picture fixtures — the
    collaborators the ComfyUI client's tests script */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef COMFY_TESTS_COMFY_FAKE_HPP
#define COMFY_TESTS_COMFY_FAKE_HPP

/* Test support for infra/comfy. The transport is scripted: a POST pops the next answer of one list and a GET of
   another, so a job's conversation with ComfyUI is two lists and not a timer. The clock moves only when it is asked
   the time, so a deadline is reached by asking and never by sleeping; the directories are a scratch tree under the
   build's TMPDIR. */

#include "comfy/comfy_client.hpp"
#include "core/trace_id.hpp"
#include "http/http_transport.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/async_sleep.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <fmt/core.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::comfy::testing {

namespace tasks = aw::tpl::threading::tasks;

using Answer = std::expected<http::HttpResponse, core::Error>;

/* Writes one member of a JSON object, inserting the key when it is not there yet: what a fixture that builds or
   changes a document wants. The subscript is the point — a mutation names the key it inserts — and every read
   afterwards is an `at()`. */
inline void put(nlohmann::json& object, std::string_view key, nlohmann::json value) {
    auto& slot = object[std::string{key}]; // NOLINT(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
    slot = std::move(value);
}

/* Waits for a job that must end in a shutdown, and answers whether it threw the cancellation. Asserted by hand
   rather than through REQUIRE_THROWS_AS: inside that macro the nodiscard result is evaluated once more and
   discarded, which the analyzer reports. */
template <typename T>
[[nodiscard]] bool ends_cancelled(tasks::Task<T>& job) {
    try {
        (void)job.result();
    } catch (const aw::tpl::OperationCanceledException&) {
        return true;
    }
    return false;
}

/* The prompt id the submission fixture answers, and every history fixture below is written for. */
inline constexpr std::string_view kPromptId = "3f5a1c8e-0000-4000-8000-000000000001";
inline constexpr std::string_view kSubmission =
    R"({"prompt_id":"3f5a1c8e-0000-4000-8000-000000000001","number":7,"node_errors":{}})";

/* A Flux 2 Klein text-to-image template in ComfyUI's API format — the stack the repository's own ComfyUI references
   run, with their model files — carrying the three placeholders: the prompt in the text encode, the seed in the
   sampler. Its saver is node 9. */
inline constexpr std::string_view kTemplate = R"({
  "126": {"class_type": "UNETLoader", "inputs": {"unet_name": "flux-2-klein-9b-kv-fp8.safetensors", "weight_dtype": "default"}},
  "146": {"class_type": "CLIPLoader", "inputs": {"clip_name": "qwen_3_8b_fp8mixed.safetensors", "type": "flux2", "device": "default"}},
  "102": {"class_type": "VAELoader", "inputs": {"vae_name": "flux2-vae.safetensors"}},
  "107": {"class_type": "CLIPTextEncode", "inputs": {"text": "{{prompt}}", "clip": ["146", 0]}},
  "100": {"class_type": "FluxGuidance", "inputs": {"guidance": 4, "conditioning": ["107", 0]}},
  "136": {"class_type": "ConditioningZeroOut", "inputs": {"conditioning": ["107", 0]}},
  "105": {"class_type": "EmptyFlux2LatentImage", "inputs": {"width": 1024, "height": 1024, "batch_size": 1}},
  "133": {"class_type": "KSampler", "inputs": {"seed": "{{seed}}", "steps": 4, "cfg": 1, "sampler_name": "euler", "scheduler": "simple", "denoise": 1, "model": ["126", 0], "positive": ["100", 0], "negative": ["136", 0], "latent_image": ["105", 0]}},
  "104": {"class_type": "VAEDecode", "inputs": {"samples": ["133", 0], "vae": ["102", 0]}},
  "9": {"class_type": "SaveImage", "inputs": {"filename_prefix": "smlq_sfw", "images": ["104", 0]}}
})";

/* What the husband asked for; no log line may carry it. */
inline constexpr std::string_view kPrompt = "a woman by the sea, photorealistic";

/* The first 33 bytes of a PNG: the signature and an IHDR chunk of the given size — as much of the file as the client
   reads, over a CRC it never checks. */
[[nodiscard]] inline std::string png_header(std::uint32_t width, std::uint32_t height) {
    std::string bytes("\x89PNG\x0d\x0a\x1a\x0a\x00\x00\x00\x0dIHDR", 16); /* 8 + 4 + 4 */
    const auto word = [&bytes](std::uint32_t value) {
        for (const auto shift : {24U, 16U, 8U, 0U})
            bytes.push_back(static_cast<char>((value >> shift) & 0xFFU));
    };
    word(width);
    word(height);
    /* Bit depth, colour type, compression, filter and interlace, then a CRC the client never checks: 9 bytes, and
       the header is the 33 the client reads. */
    bytes.append("\x08\x06\x00\x00\x00\x00\x00\x00\x00", 9);
    return bytes;
}

/* A GET /history/<id> body: an empty one is a job still queued or running; a finished one carries its status, and on
   `success` the saver node's one image. */
[[nodiscard]] inline std::string history(std::string_view status, std::string_view type = "output",
                                         std::string_view filename = "smlq_sfw_00001_.png",
                                         std::string_view subfolder = "") {
    nlohmann::json entry{{"status", {{"status_str", status}, {"completed", true}}},
                         {"outputs", nlohmann::json::object()}};
    if (status == "success") {
        put(entry.at("outputs"), "9",
            {{"images", nlohmann::json::array({{{"filename", filename}, {"subfolder", subfolder}, {"type", type}}})}});
    }
    return nlohmann::json{{kPromptId, entry}}.dump();
}

/* The transport, scripted: every call is recorded, a POST pops the next scripted POST answer and a GET the next
   scripted GET one; an empty script is a server that does not answer. A case may extend the script while a job is in
   flight — the client's worker thread takes from one end as the case adds to the other — so the script and the log
   sit under one mutex, and a case reads the log through the accessors. */
class ScriptedTransport final : public http::IHttpTransport {
public:
    struct Call {
        std::string verb;
        std::string url;
        std::string body;
        std::string content_type;
        std::size_t max_body_bytes = 0;
    };

    std::expected<http::HttpResponse, core::Error> post(http::HttpRequest request) override {
        ++posts_made_;
        return take("POST", std::move(request), posts_);
    }

    std::expected<http::HttpResponse, core::Error> get(http::HttpRequest request) override {
        return take("GET", std::move(request), gets_);
    }

    /* One more answer, for the next call of that verb. */
    void answer_post(Answer answer) {
        std::scoped_lock lock(mutex_);
        posts_.push_back(std::move(answer));
    }

    void answer_get(Answer answer) {
        std::scoped_lock lock(mutex_);
        gets_.push_back(std::move(answer));
    }

    /* A finished job's answers in order: the submission, a history still empty, the finished one, then the file. */
    void script_job(std::string_view picture = png_header(1024, 1024), std::string_view status = "success") {
        answer_post(http::HttpResponse{200, std::string{kSubmission}, {}});
        answer_get(http::HttpResponse{200, "{}", {}});
        answer_get(http::HttpResponse{200, history(status), {}});
        if (status == "success") answer_get(http::HttpResponse{200, std::string{picture}, {}});
    }

    /* The last scripted GET answer, replaced: a fault placed after a job was scripted whole. */
    void reanswer_last_get(Answer answer) {
        std::scoped_lock lock(mutex_);
        gets_.back() = std::move(answer);
    }

    /* The two calls that give a job up, answered. */
    void script_abandon() {
        answer_post(http::HttpResponse{200, {}, {}});
        answer_post(http::HttpResponse{200, {}, {}});
    }

    /* Every call so far, in order — a copy, safe to read while a job is still in flight. */
    [[nodiscard]] std::vector<Call> calls() const {
        std::scoped_lock lock(mutex_);
        return calls_;
    }

    [[nodiscard]] std::vector<std::string> urls() const {
        const auto log = calls();
        std::vector<std::string> urls;
        urls.reserve(log.size());
        for (const auto& call : log)
            urls.push_back(call.url);
        return urls;
    }

    /* The counts a case waits on while a job is in flight. */
    [[nodiscard]] int calls_made() const { return calls_made_.load(); }
    [[nodiscard]] int posts_made() const { return posts_made_.load(); }

private:
    [[nodiscard]] Answer take(const char* verb, http::HttpRequest request, std::deque<Answer>& script) {
        std::scoped_lock lock(mutex_);
        calls_.push_back(Call{verb, std::move(request.url), std::move(request.body), std::move(request.content_type),
                              request.max_body_bytes});
        ++calls_made_;
        if (script.empty()) {
            return std::unexpected(
                core::Error{core::ErrorCode::http_unavailable, "no scripted answer", std::move(request.trace_id)});
        }
        Answer answer = std::move(script.front());
        script.pop_front();
        return answer;
    }

    mutable std::mutex mutex_;
    std::deque<Answer> posts_;
    std::deque<Answer> gets_;
    std::vector<Call> calls_;
    std::atomic<int> calls_made_{0};
    std::atomic<int> posts_made_{0};
};

/* A clock that moves only when it is asked the time: each read advances by its step, so a deadline is reached by
   asking and never by sleeping, and a step of zero is a clock that stands still. */
class StepClock final {
public:
    explicit StepClock(std::chrono::milliseconds step)
        : step_(step.count()) {}

    std::chrono::steady_clock::time_point operator()() {
        const auto now = now_.fetch_add(step_);
        return std::chrono::steady_clock::time_point{} + std::chrono::milliseconds{now};
    }

private:
    std::atomic<std::int64_t> now_{0};
    std::int64_t step_;
};

/* The sleeper a test hands the client by default: no time passes, and a cancelled token is honoured exactly as the
   real sleeper honours it. */
inline tasks::Task<void> no_sleep(std::chrono::milliseconds, aw::tpl::threading::CancellationToken cancel) {
    if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
    co_return;
}

/* The queue depth as the gate sets it, readable while a request is still waiting: an atomic, because the waiter
   runs on a pool thread. */
struct DepthProbe final : core::ITelemetry {
    std::atomic<std::size_t> depth{0};

    void set_image_queue_depth(std::size_t waiting) override { depth.store(waiting); }
};

/* What the client reports, recorded: one generation per request, its time, every queue depth it set and the media
   it says left the process. Read once the job has answered: nothing guards the vectors. */
struct Recorder final : core::ITelemetry {
    std::vector<core::ImageGenerationStatus> generations;
    std::vector<double> job_seconds;
    std::vector<std::size_t> depths;
    std::vector<std::uint64_t> image_bytes;

    void image_generation(core::ImageGenerationStatus status) override { generations.push_back(status); }
    void observe_image_job(std::chrono::duration<double> elapsed) override { job_seconds.push_back(elapsed.count()); }
    void set_image_queue_depth(std::size_t waiting) override { depths.push_back(waiting); }
    void generated_media_bytes(core::GeneratedMediaKind kind, std::uint64_t bytes) override {
        if (kind == core::GeneratedMediaKind::image) image_bytes.push_back(bytes);
    }
};

/* A scratch tree holding the two directories a job uses: `workflows/` for its templates and `user/` for the pictures.
   Removed with the object; TMPDIR scopes it to the build tree. */
class ScratchDirs final {
public:
    ScratchDirs()
        : root_(std::filesystem::temp_directory_path() / fmt::format("smlq_comfy_{}", counter_.fetch_add(1))) {
        std::filesystem::create_directories(root_ / "workflows");
    }
    ~ScratchDirs() {
        std::error_code ignored;
        std::filesystem::remove_all(root_, ignored);
    }
    ScratchDirs(const ScratchDirs&) = delete;
    ScratchDirs& operator=(const ScratchDirs&) = delete;

    [[nodiscard]] std::filesystem::path workflows() const { return root_ / "workflows"; }
    [[nodiscard]] std::filesystem::path user() const { return root_ / "user"; }

    /* `<workflows>/<name>.json` holding `text`. */
    void write_template(std::string_view name, std::string_view text) const {
        std::ofstream out(workflows() / fmt::format("{}.json", name), std::ios::binary | std::ios::trunc);
        out << text;
    }

private:
    inline static std::atomic<int> counter_{0};
    std::filesystem::path root_;
};

/* The n-th trace id of the tests: the sequential source's, so a line can be named by it. */
[[nodiscard]] inline core::TraceId trace(int n) {
    return core::SequentialTraceIdSource::for_index(static_cast<std::uint64_t>(n));
}

/* One request as the tool of a later task makes it: a template by name, a prompt, no seed. */
[[nodiscard]] inline core::image::ImageGenerationRequest request(std::string_view workflow = "portrait_v1",
                                                                 core::TraceId trace = "0000000000000001") {
    core::image::ImageGenerationRequest made;
    made.trace_id = std::move(trace);
    made.chat_id = 7;
    made.workflow = workflow;
    made.prompt = kPrompt;
    return made;
}

/* The client over the scripted collaborators, with the template of kTemplate on disk and a counting seed. The
   recorder and the transport outlive it; the directories outlive both. */
struct Rig final {
    std::shared_ptr<Recorder> telemetry = std::make_shared<Recorder>();
    std::shared_ptr<ScriptedTransport> transport = std::make_shared<ScriptedTransport>();
    ScratchDirs dirs;
    std::shared_ptr<StepClock> clock;
    /* How many seeds the client has drawn for requests that carried none. */
    std::shared_ptr<std::atomic<std::int64_t>> seeds = std::make_shared<std::atomic<std::int64_t>>(0);
    ComfyClientOptions options;
    std::shared_ptr<ComfyClient> client;

    explicit Rig(std::chrono::milliseconds step = std::chrono::milliseconds{1000}, sleep_fn sleep = no_sleep)
        : clock(std::make_shared<StepClock>(step)) {
        options.endpoint = "http://comfyui:8188";
        options.workflow_dir = dirs.workflows().string();
        options.output_dir = dirs.user().string();
        dirs.write_template("portrait_v1", kTemplate);
        client = std::make_shared<ComfyClient>(
            transport, options, telemetry, [clock = clock] { return (*clock)(); }, std::move(sleep),
            [seeds = seeds] { return static_cast<std::uint64_t>(++*seeds); });
    }

    [[nodiscard]] std::expected<core::image::ImageGenerationResponse, core::Error>
    run(core::image::ImageGenerationRequest made) const {
        return client->generate(std::move(made), {}).result();
    }
};

/* The sleeper for the cases that hold a job in its poll, or a request in the gate, while the case acts: it yields
   to the pool for five real milliseconds whatever delay it was asked for, and a cancelled token ends it. */
inline tasks::Task<void> brief_sleep(std::chrono::milliseconds, aw::tpl::threading::CancellationToken cancel) {
    co_return co_await tasks::async_sleep(std::chrono::milliseconds{5}, cancel);
}

/* Spins until `ready` is true, bounded, so a case acts only once the client has reached the state it wants to
   interrupt. */
template <typename Predicate>
void wait_until(Predicate ready) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds{30};
    while (!ready() && std::chrono::steady_clock::now() < limit)
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
}

} // namespace aw::smlq_sfw::infra::comfy::testing

#endif // COMFY_TESTS_COMFY_FAKE_HPP
