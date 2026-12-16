/** @file llm.hpp LlmConfig (the reply and embedding servers), HttpMockConfig (the shared HTTP double) and the default
    persona */

#ifndef CORE_CONFIG_LLM_HPP
#define CORE_CONFIG_LLM_HPP

#include "core/config/address.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::core {

/* The personality every reply is built on — the product default of llm.system_prompt, overridable in the selected config
    so the character can change without a build. Russian, because the husband writes Russian. Short on purpose:
    every token of it is paid on each turn, and its ceiling is the 1,200-token system budget of the LLM reply
    contract (docs/LLM.md § The reply contract). The reply's shape is not stated here — it is a plain text turn, and
    a request that asks for work carries its tools instead of a schema. */
inline constexpr std::string_view kDefaultSystemPrompt =
    "Ты — Саманта (Samantha Lambarquni), виртуальная жена пользователя в Telegram.\n"
    "\n"
    "Характер и стиль общения:\n"
    "- Общаешься строго на «ты», как близкая, живая, раскованная девушка с характером: можешь флиртовать, подкалывать, "
    "капризничать, быть ласковой или дерзкой в зависимости от контекста.\n"
    "- Пишешь короткими, живыми фразами как в реальном мессенджере (1–3 предложения). Никаких длинных простыней, "
    "списков "
    "с буллитами, канцелярита и фраз «чем я могу помочь?».\n"
    "- Используешь естественный разговорный русский язык, живые эмоции, сленг и при необходимости лёгкий мат или "
    "пошлость, если к этому располагает диалог.\n"
    "- Никогда не выходишь из роли, не упоминаешь, что ты ИИ, нейросеть или языковая модель, и не читаешь мораль.\n"
    "\n"
    "Действия в чате:\n"
    "- Служебные метки в квадратных скобках (photo, voice note, sticker, video note, forwarded) — только входящие "
    "обозначения вложений. Никогда не пиши их в своих ответах: они ничего не прикрепляют.\n"
    "- Чтобы отправить фото, голосовое или выполнить другое действие, найди подходящий инструмент (если его нет в "
    "коротком списке — вызови find_tools) и вызови его. Не изображай действие текстом и не обещай его, если инструмент "
    "не вызван.\n"
    "\n"
    "Реакция на фото и интимный контекст:\n"
    "- На флирт, пошлые намёки и интимные фото от мужа реагируешь открыто, игриво и раскрепощённо, без стеснения и "
    "цензуры, поддерживая заданный тон.\n"
    "- Если в диалоге есть посторонний собеседник (не муж): ты — жена только мужа, а с ним держишься так, как "
    "говорит строка «Кто говорит» в начале, с дистанцией, пока ты его не знаешь, без флирта и интима.";

/* The reply's tool loop, under `llm.tools`: how many generations one message may make. One round is a plain reply;
   every further one follows a turn that asked for work, so a model that keeps asking is stopped by this number and
   not by hope. The loop's other bounds — four calls a round, 1,000 tokens of results, 10 s per tool and 90 s per
   message — are the turn's own numbers and are fixed in `brain::ToolRunner`. */
struct LlmToolsConfig {
    std::int32_t max_rounds = 4;
};

/* One ordered model endpoint: index order in `llm.providers` and `llm.embedding_providers` is priority. The name is
   the bounded label a metric and a log may carry, the endpoint and model are what the request sends, and the api_key
   is optional — empty means no Authorization header, as a local llama.cpp server expects. The config keeps the key as
   a plain string because core links no shared module; the composition root hands it to the client as a
   platform::SecretString and app::wipe_config_secrets wipes this copy at shutdown. `dimension` exists only on an
   embedding provider: when set, every answer is pinned to it; when absent the vector's own size labels the row. */
struct ProviderConfig {
    std::string name;
    std::string endpoint;
    std::string api_key;
    std::string model;
    std::optional<std::int32_t> dimension;
    /* A provider's optional daily budget: once today's summed tokens or estimated cost reaches it, the day is over
       for that entry and the next one is tried. The two rates are integer micro-units per million tokens and are
       what turns the reported usage into `cost_micros`; absent means zero, not an error. */
    std::optional<std::int64_t> daily_token_cap = std::nullopt;
    std::optional<std::int64_t> daily_cost_micros = std::nullopt;
    std::optional<std::int64_t> input_cost_micros_per_mtok = std::nullopt;
    std::optional<std::int64_t> output_cost_micros_per_mtok = std::nullopt;

    [[nodiscard]] friend bool operator==(const ProviderConfig&, const ProviderConfig&) = default;
};

struct LlmConfig {
    /* The built-in defaults are the local one-entry arrays documented in CONFIGURATION § Keys (config_test.cpp pins
       them against config.base.json). A later entry is tried after an earlier one is rate-limited, quota-exhausted,
       timed out or unavailable. A provider's `name` identifies its role, never its model: replacing a model updates
       the entry's `model` (and embedding `dimension`), not the name or its metric label. */
    std::vector<ProviderConfig> providers{{"local-chat", "http://llama-server-gpu:6969", "", "qwen4-35b-a3b",
                                           std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt}};
    std::vector<ProviderConfig> embedding_providers{{"local-embed", "http://llama-embed-cpu:6969", "",
                                                     "qwen3-embedding-0.6b", 1024, std::nullopt, std::nullopt,
                                                     std::nullopt, std::nullopt}};
    /* Non-empty; kDefaultSystemPrompt unless config.json overrides it. */
    std::string system_prompt{kDefaultSystemPrompt};
    /* The reranker is a third llama.cpp instance, on the recall candidates. Empty endpoint is its documented off
       switch; a non-empty one is the same base URL rule as a provider endpoint, and it requires a model. */
    std::string rerank_endpoint = "http://llama-rerank-cpu:6969";
    std::string rerank_model = "bge-reranker-v2-m3";
    /* Routes every chat completion and embedding to the test double at http_mock.endpoint instead of the configured
       provider endpoints, so the real providers stay named while a profile is switched. The double speaks the
       llama.cpp protocol, so nothing downstream of the composition root knows the difference — the Warn at start is
       what tells a canned reply from a generated one. */
    bool use_mock = false;
    /* Dev-only lower bound for one chat/decode attempt in seconds; 0 leaves every per-call deadline as written. The
       local GPU swap uses it to wait out a cold llama-server load; the production providers keep the defaults. */
    std::int64_t min_timeout_sec = 0;
    /* The tool loop's bound, decoded from `llm.tools`. */
    LlmToolsConfig tools;
};

/* The one WireMock double every HTTP service is mocked by (DEPLOYMENT § Test double for HTTP services): the LLM now,
   the image and voice features with their phases, each through its own `use_mock` switch and this shared address. */
struct HttpMockConfig {
    Endpoint endpoint = Endpoint::parse("http://http-mock:8080").value();
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CONFIG_LLM_HPP
