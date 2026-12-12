/** @file llm_client.hpp The model as a case scripts it: an embedding the note tools ask for, and no generation */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef TOOLS_TESTS_FAKES_LLM_CLIENT_HPP
#define TOOLS_TESTS_FAKES_LLM_CLIENT_HPP

/* The note tools need `embed` and nothing else: a case sets the vector the server would answer — or the one failure —
   and reads the inputs in order. A generation is not a tool's call, so it is `llm_unavailable` rather than a scripted
   reply a case could mistake for the tool's own. */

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

    [[nodiscard]] tasks::Task<std::expected<llm::GenerateResponse, core::Error>>
    generate(llm::GenerateRequest request, aw::tpl::threading::CancellationToken) override {
        co_return std::unexpected(core::Error{core::ErrorCode::llm_unavailable, "the fake model does not generate",
                                              std::move(request.trace_id)});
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
