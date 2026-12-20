/** @file graph_rig.hpp E2eGraph — the real turn graph over E2eChannel: the production Orchestrator assembly with the
    scripted model and every real-time element injected, the pauses on the channel's own clock when a case paces a
    reply. Test support, never public. */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef APP_TESTS_E2E_GRAPH_RIG_HPP
#define APP_TESTS_E2E_GRAPH_RIG_HPP

#include "channel_rig.hpp"

#include "brain/orchestrator.hpp"
#include "brain/prompt_source.hpp"
#include "brain/turn_pipeline.hpp"
#include "core/llm/illm_client.hpp"
#include "core/storage/deferred_turn_store.hpp"

#include "brain/tests/testing.hpp"

#include "wiring/turn_intake.hpp"
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace e2e {

namespace brain = aw::smlq_sfw::brain;
namespace core = aw::smlq_sfw::core;

/* The recall query rewrite is a plain completion too: its instruction sits second instead of the reply's prompt. */
[[nodiscard]] inline bool is_recall_rewrite(const cllm::GenerateRequest& request) {
    return request.messages.size() > 1 && request.messages.at(1).content.starts_with("Перепиши последнюю строку");
}

/* The model the graph script writes: replies, an empty facts answer, a neutral mood delta and a neutral standing
   delta by schema, and a one-dimensional embedding. Every request is kept, so a prompt case asserts what the model was
   told; the standing's answer is a case's to set, because the caps it meets are what that case pins. */
struct E2eModel final : cllm::ILLMClient {
    mutable std::mutex mu;
    std::vector<cllm::GenerateRequest> requests;
    std::string reply = "готово";
    /* What a recall rewrite answers: empty makes it fall back to the raw query unless a case scripts one. */
    std::string rewrite_reply;
    /* What a standing proposal answers: nothing moves unless a case asks for more. */
    std::string attitude_answer = R"({"closeness_delta":0.0,"trust_delta":0.0})";

    /* The script, set between turns: the next proposal reads it. */
    void set_attitude_answer(std::string answer) {
        std::scoped_lock lock(mu);
        attitude_answer = std::move(answer);
    }

    void set_rewrite_answer(std::string answer) {
        std::scoped_lock lock(mu);
        rewrite_reply = std::move(answer);
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken) override {
        std::string standing;
        {
            std::scoped_lock lock(mu);
            requests.push_back(request);
            standing = attitude_answer;
        }
        cllm::GenerateResponse response;
        switch (request.response_schema) {
        case cllm::ResponseSchema::reply:
            /* A recall-rewrite request is a plain completion too: an empty answer makes it fall back to the raw
               query, so a case that is not about the rewrite keeps the query it always embedded. */
            if (is_recall_rewrite(request)) {
                response.reply = rewrite_reply;
            } else {
                response.reply = reply;
            }
            break;
        case cllm::ResponseSchema::facts:
            response.text = R"({"facts":[]})";
            break;
        case cllm::ResponseSchema::mood:
            response.text = R"({"valence_delta":0.0,"arousal_delta":0.0,"energy_delta":0.0})";
            break;
        case cllm::ResponseSchema::attitude:
            response.text = standing;
            break;
        case cllm::ResponseSchema::photo_prompt:
            response.text = R"({"prompt":"P","negative_prompt":"N"})";
            break;
        case cllm::ResponseSchema::photo_verdict:
            response.text = R"({"accepted":true,"fix":""})";
            break;
        }
        co_return response;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<cllm::EmbeddingResponse, core::Error>>
    embed(cllm::EmbeddingRequest) override {
        co_return cllm::EmbeddingResponse{.model = "embed-test", .vector = {1.0F}};
    }
    [[nodiscard]] std::vector<cllm::GenerateRequest> recorded() const {
        std::scoped_lock lock(mu);
        return requests;
    }
};

/* The reply completions alone, not the recall rewrite that also carries the reply schema. */
[[nodiscard]] inline std::vector<cllm::GenerateRequest> reply_requests(const E2eModel& model) {
    std::vector<cllm::GenerateRequest> chosen;
    for (const auto& request : model.recorded())
        if (request.response_schema == cllm::ResponseSchema::reply && !is_recall_rewrite(request))
            chosen.push_back(request);
    return chosen;
}

/* What a case pins about the turn's own time. `echo_delay` is the fixed draw of the delay policy, the burst's own
   pause in front of the first piece; zero, the default, makes that one nothing. A later piece's pause is the draw
   moved up to the chat's quota, as in production — 3,250 ms at the default whatever `echo_delay` is — and the plain
   rig only records it: the sleeper never suspends and the clock stays still, so the channel's bucket still refuses a
   third piece. `clocked_sleep` makes the sleeper spend each pause it is asked for on the one steady clock the
   channel's buckets read — and hands the turn the same clock — so a reply of several pieces meets the per-chat quota
   the way it does live, only on the injected clock. */
struct GraphPacing {
    std::chrono::milliseconds echo_delay{};
    bool clocked_sleep = false;
};

/* The channel, the real store and writer, the scripted model and the production Orchestrator over deterministic time.
   A turn flows channel -> bus -> TurnIntake -> turn handler -> pipeline -> SendMessageCommand -> the fake channel's
   outcome, exactly as in the app; only the collaborators and the clocks differ. The chat's `sendMessage` quota
   reaches the pipeline the way the app hands it over: the channel's own `telegram.message_rate`. */
class E2eGraph {
public:
    explicit E2eGraph(ChannelOptions options = {}, GraphPacing pacing = {});
    ~E2eGraph();
    E2eGraph(const E2eGraph&) = delete;
    E2eGraph& operator=(const E2eGraph&) = delete;

    [[nodiscard]] E2eChannel& channel() { return channel_; }
    [[nodiscard]] std::shared_ptr<E2eModel> model() const { return model_; }
    [[nodiscard]] const brain::testing::RecordingSleep& sleep() const { return sleep_; }
    /* The pauses the turn asked the sleeper for so far, in order. */
    [[nodiscard]] std::vector<std::chrono::milliseconds> asked_pauses() const;
    [[nodiscard]] brain::testing::FakeClock& steady() { return steady_; }
    [[nodiscard]] brain::testing::FixedWallClock& wall() { return wall_; }

private:
    E2eChannel channel_;
    std::shared_ptr<core::IDeferredTurnStore> deferred_;
    std::shared_ptr<E2eModel> model_;
    std::shared_ptr<brain::IPromptSource> prompt_;
    brain::testing::RecordingSleep sleep_;
    brain::testing::FakeClock steady_;
    brain::testing::FixedWallClock wall_{std::chrono::system_clock::time_point{}};
    std::unique_ptr<brain::Orchestrator> orchestrator_;
    std::unique_ptr<brain::IProactiveEngine> proactive_;
    std::unique_ptr<aw::smlq_sfw::app::wiring::TurnIntake> intake_;
};

} // namespace e2e

#endif // APP_TESTS_E2E_GRAPH_RIG_HPP
