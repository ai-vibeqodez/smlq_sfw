/** @file test_tool_index.cpp The catalog's retrieval index: the lazy build, the ranking and its tie, the vectors it
    cannot compare, and the failed build that retries */

#include "tools/tool_index.hpp"
#include "tools_fixture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain {

namespace btools = testing::tooled;

namespace {

/* The trace the cases stamp on the embedding requests; built per call, so no static std::string is initialized. */
core::TraceId trace() {
    return "0123456789abcdef";
}

/* The catalog one version of, as a turn hands it over. */
core::ToolCatalog catalog(std::vector<core::ToolSpec> specs, std::int32_t version = 1) {
    return core::ToolCatalog{.version = version, .specs = std::move(specs)};
}

/* One vector per tool name, and the query's own: the indexed text starts with the name, so a case ranks by name. */
std::function<std::expected<std::vector<float>, core::Error>(std::string_view)>
vectors(std::vector<std::pair<std::string, std::vector<float>>> named, std::vector<float> query) {
    return [named = std::move(named),
            query = std::move(query)](std::string_view input) -> std::expected<std::vector<float>, core::Error> {
        for (const auto& [name, vector] : named) {
            if (input.starts_with(name)) return vector;
        }
        return query;
    };
}

} // namespace

/* The build is lazy and keyed on the catalog's version: the first find embeds every entry and the query, and a
   second find of the same catalog embeds only its query. */
TEST_CASE("brain: the tool index builds lazily, once per catalog version", "[brain][tools]") {
    auto llm = std::make_shared<btools::ScriptedLlm>();
    ToolIndex index{llm};
    const auto one = catalog(
        {btools::spec("alpha", 10, "первый"), btools::spec("beta", 10, "второй"), btools::spec("gamma", 10, "третий")});
    llm->embed_of = vectors({{"alpha", {1.0F, 0.0F}}, {"beta", {1.0F, 0.0F}}, {"gamma", {1.0F, 0.0F}}}, {1.0F, 0.0F});

    const auto first = index.find(one, trace(), "найти").result();
    REQUIRE(first.has_value());
    REQUIRE(llm->embeds.load() == 4); /* three entries and one query */
    /* All three are the query's own direction, so the tie is the catalog's order. */
    REQUIRE(*first == std::vector<std::string>{"alpha", "beta", "gamma"});

    const auto second = index.find(one, trace(), "найти").result();
    REQUIRE(second.has_value());
    REQUIRE(llm->embeds.load() == 5); /* the query alone */

    /* A new catalog version rebuilds: the registry can have changed under the index. */
    const auto rebuilt = index.find(catalog(one.specs, 2), trace(), "найти").result();
    REQUIRE(rebuilt.has_value());
    REQUIRE(llm->embeds.load() == 9);
}

/* The ranking is the cosine's, best first, and a tie keeps the catalog's order; `top_k` is the caller's. */
TEST_CASE("brain: the index ranks by cosine and keeps the catalog's order on a tie", "[brain][tools]") {
    auto llm = std::make_shared<btools::ScriptedLlm>();
    ToolIndex index{llm};
    const auto tools =
        catalog({btools::spec("alpha"), btools::spec("beta"), btools::spec("gamma"), btools::spec("delta")});
    llm->embed_of =
        vectors({{"alpha", {1.0F, 0.0F}}, {"beta", {0.0F, 1.0F}}, {"gamma", {1.0F, 0.0F}}, {"delta", {0.5F, 0.5F}}},
                {1.0F, 0.0F});

    const auto found = index.find(tools, trace(), "найти", 2).result();
    REQUIRE(found.has_value());
    /* alpha and gamma both score 1 and alpha comes first; delta's 0.707 is third and beta's 0 last. */
    REQUIRE(*found == std::vector<std::string>{"alpha", "gamma"});
    REQUIRE(*index.find(tools, trace(), "найти", 4).result() ==
            std::vector<std::string>{"alpha", "gamma", "delta", "beta"});
}

/* A pair with no direction cannot be ranked: a zero norm, a non-finite component and another length are all
   skipped, and a query with no direction finds nothing. */
TEST_CASE("brain: a vector the cosine cannot compare is skipped", "[brain][tools]") {
    auto llm = std::make_shared<btools::ScriptedLlm>();
    ToolIndex index{llm};
    const auto tools =
        catalog({btools::spec("zero"), btools::spec("nan"), btools::spec("short"), btools::spec("good")});
    llm->embed_of = vectors({{"zero", {0.0F, 0.0F}},
                             {"nan", {std::numeric_limits<float>::quiet_NaN(), 0.0F}},
                             {"short", {1.0F, 0.0F, 0.0F}},
                             {"good", {1.0F, 0.0F}}},
                            {1.0F, 0.0F});

    REQUIRE(*index.find(tools, trace(), "найти").result() == std::vector<std::string>{"good"});
    llm->embed_of = [](std::string_view) -> std::expected<std::vector<float>, core::Error> {
        return std::vector<float>{0.0F, 0.0F};
    };
    REQUIRE(*index.find(catalog(tools.specs, 2), trace(), "найти").result() == std::vector<std::string>{});
}

/* A failed build leaves nothing behind — a partial index would hide the tools it never reached — and the next
   lookup starts it again from the first entry. */
TEST_CASE("brain: a failed build retries on the next lookup", "[brain][tools]") {
    auto llm = std::make_shared<btools::ScriptedLlm>();
    ToolIndex index{llm};
    const auto tools = catalog({btools::spec("alpha"), btools::spec("beta"), btools::spec("gamma")});
    llm->embed_of = [](std::string_view input) -> std::expected<std::vector<float>, core::Error> {
        if (input.starts_with("beta"))
            return std::unexpected(core::Error{core::ErrorCode::llm_unavailable, "scripted"});
        return std::vector<float>{1.0F, 0.0F};
    };

    REQUIRE_FALSE(index.find(tools, trace(), "найти").result().has_value());
    REQUIRE(llm->embeds.load() == 2); /* alpha, then beta failed */
    REQUIRE(llm->embedded.size() == 2);

    /* The embedder answers now: the next lookup builds the whole index again. */
    llm->embed_of = [](std::string_view) -> std::expected<std::vector<float>, core::Error> {
        return std::vector<float>{1.0F, 0.0F};
    };
    const auto retried = index.find(tools, trace(), "найти").result();
    REQUIRE(retried.has_value());
    /* The retry embedded all three entries again and then the query. */
    REQUIRE(llm->embeds.load() == 6);
    REQUIRE(retried->size() == 3);
}

} // namespace aw::smlq_sfw::brain
