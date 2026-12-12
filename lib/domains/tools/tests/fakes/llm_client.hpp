/** @file llm_client.hpp The model as a case scripts it: an embedding the note tools ask for, and the photo tool's
    generations — scripted in order, or none */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef TOOLS_TESTS_FAKES_LLM_CLIENT_HPP
#define TOOLS_TESTS_FAKES_LLM_CLIENT_HPP

/* The note tools need `embed` and nothing else: a case sets the vector the server would answer — or the one failure —
   and reads the inputs in order. A generation is answered from a script the photo cases write, one answer per call in
   order; with no script it is `llm_unavailable`, so a case cannot mistake an unscripted reply for the tool's own. */

#include "core/error.hpp"
#include "core/llm/illm_client.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tools_test {

namespace core = aw::smlq_sfw::core;
namespace llm = aw::smlq_sfw::core::llm;
namespace tasks = aw::tpl::threading::tasks;

struct FakeLlm final : llm::ILLMClient {
    llm::EmbeddingResponse answer{.model = "fake-embed", .vector = {1.0F, 0.0F}};
    std::optional<core::Error> embed_failure;
    std::vector<std::string> inputs;

    /* The calls in the order they ran, shared with the store fake: that is how a case pins store-then-embed. */
    std::vector<std::string>* steps = nullptr;

    /* The generations in the order they ran, and the answers in the order they are asked for: one JSON object in
       `text`, as a schema answer arrives, or the one failure. An exhausted script is `llm_unavailable`. */
    std::vector<llm::GenerateRequest> generations;
    std::vector<std::expected<llm::GenerateResponse, core::Error>> script;

    [[nodiscard]] tasks::Task<std::expected<llm::GenerateResponse, core::Error>>
    generate(llm::GenerateRequest request, aw::tpl::threading::CancellationToken) override {
        if (script.empty()) {
            co_return std::unexpected(core::Error{core::ErrorCode::llm_unavailable, "the fake model does not generate",
                                                  std::move(request.trace_id)});
        }
        auto scripted_answer = std::move(script.front());
        script.erase(script.begin());
        generations.push_back(std::move(request));
        co_return std::move(scripted_answer);
    }

    [[nodiscard]] tasks::Task<std::expected<llm::EmbeddingResponse, core::Error>>
    embed(llm::EmbeddingRequest request) override {
        if (steps != nullptr) steps->emplace_back("embed");
        inputs.push_back(std::move(request.input));
        if (embed_failure) co_return std::unexpected(*embed_failure);
        co_return answer;
    }
};

} // namespace tools_test

#endif // TOOLS_TESTS_FAKES_LLM_CLIENT_HPP
