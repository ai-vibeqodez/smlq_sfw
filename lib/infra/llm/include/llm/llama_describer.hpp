/** @file llama_describer.hpp LlamaDescriber — the vision projector's client on the reply server, and
    make_image_description_body */

#ifndef INFRA_LLM_LLAMA_DESCRIBER_HPP
#define INFRA_LLM_LLAMA_DESCRIBER_HPP

/* The describer behind core::media::IImageDescriber: builds one /v1/chat/completions request whose user turn is a
   text part (the describer prompt) and an image part (the bytes as a base64 data URI), retries a transient failure
   once, validates the envelope through the reply's own validator and cuts the text to `media.description_max_chars`
   at a code-point boundary. It talks to the reply server — the one llama.cpp instance that loads the model and its
   projector — so Seeing adds a requester and no service (docs/DOCKER.md § Profiles). It owns its own transport handle
   and thread, as the transcriber does, so an image never takes a reply worker; the composition root is the only place
   that names it. */

#include "core/media/imedia.hpp"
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

namespace aw::smlq_sfw::infra::llm {

struct LlamaDescriberOptions {
    std::string endpoint; /* base URL, no trailing slash: "http://llama-server-cpu:6969" — the reply server's */
    std::string
        model; /* what the server was started with, sent as `model`; `media.vision_model`, else the primary chat provider's model */
    /* The describer's instruction. Part of the cache identity, and bounded by the adapter's own reserve. */
    std::string prompt;
    std::chrono::milliseconds connect_timeout{2000};
    /* One forward pass of an image under a short prompt answers in a few seconds; past thirty the reply is late
       whether or not it would have been right (docs/LLM.md § Seeing). */
    std::chrono::milliseconds total_timeout{30000};
    /* The one retry waits this long, as the transcriber's does: an image is on the reply's critical path. */
    std::chrono::milliseconds retry_delay{250};
    /* The description's reserve: a 2,000-character description is well under 1,024 tokens. */
    std::int32_t max_tokens = 1024;
    /* Description is transcription of what is seen, not composition: the least creative sampling. */
    double temperature = 0.2;
    /* `media.description_max_chars`: the cut applied to the answer, at a code-point boundary. */
    std::uint32_t description_max_chars = 2000;
};

/* src/description_cache.hpp's store, named here because a member holds it: the caller never sees the type, and a
   shared_ptr needs no complete definition in this header. */
class DescriptionCache;

/* `text` cut to at most `max_chars` code points, never inside one; a cut this wide is a whole description. */
[[nodiscard]] std::string truncate_at_code_point(std::string_view text, std::uint32_t max_chars);

class LlamaDescriber final : public core::media::IImageDescriber {
public:
    /* `transport` is used from the worker's thread only. One worker thread is the whole concurrency: Brain answers one
       message at a time (RULE-BRAIN-01), so a second image is one the lane is not asking for yet. `clock` times the
       latency histogram — the composition root passes the steady clock, a test its own. */
    LlamaDescriber(std::shared_ptr<http::IHttpTransport> transport, LlamaDescriberOptions options,
                   std::shared_ptr<core::ITelemetry> telemetry,
                   std::function<std::chrono::steady_clock::time_point()> clock);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::media::ImageDescription, core::Error>>
    describe(core::media::ImageRequest request, aw::tpl::threading::CancellationToken cancel) override;

private:
    /* The attempts the image gets: the first, and at most one retry. */
    static constexpr std::size_t kAttempts = 2;

    std::shared_ptr<http::IHttpTransport> transport_;
    LlamaDescriberOptions options_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    std::function<std::chrono::steady_clock::time_point()> clock_;
    /* The digest-keyed description store: bounded, and separate from Hearing's. Declared before the worker so the
       worker's thread is joined before it goes away. */
    std::shared_ptr<DescriptionCache> cache_;
    http::HttpWorker worker_;
};

/* The request body of one description, as the server receives it. Separate from the client so the image part has one
   owner and a test can compare it to docs/LLM.md § Seeing. */
[[nodiscard]] std::string make_image_description_body(const core::media::ImageRequest& request,
                                                      const LlamaDescriberOptions& options);

} // namespace aw::smlq_sfw::infra::llm

#endif // INFRA_LLM_LLAMA_DESCRIBER_HPP
