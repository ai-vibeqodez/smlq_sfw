aw_smlq_sfw__add_domain(llm
    SOURCES
        src/completion_stream.cpp
        src/description_cache.cpp
        src/llama_client.cpp
        src/llama_describer.cpp
        src/llama_embedding.cpp
        src/llama_rerank.cpp
        src/llama_request.cpp
        src/response_validator.cpp
    TEST_SOURCES
        tests/description_cache_test.cpp
        tests/describer_test.cpp
        tests/embedding_test.cpp
        tests/facts_schema_test.cpp
        tests/llm_test.cpp
        tests/photo_schema_test.cpp
        tests/provider_caps_test.cpp
        tests/provider_test.cpp
        tests/rerank_test.cpp
        tests/stream_test.cpp
        tests/validator_test.cpp
    DEPS
        smlq_sfw::core
        smlq_sfw::http
        smlq_sfw::platform
        smlq_sfw::sha256
        nlohmann_json::nlohmann_json
        fmt::fmt
        aw::aw_tpl
    PRIVATE_DEPS
        smlq_sfw::telemetry
        CURL::libcurl
)

# The server's answer is untrusted: a malformed envelope must be an Error, never an exception or a bad read. The
# target exists only under SMLQ_FUZZ (the clang-22-libstdcxx-fuzz preset); see docs/FUZZING.md.
aw_smlq_sfw__add_fuzz_target(llm completion
    SOURCE tests/fuzz/completion_fuzz.cpp
    CORPUS tests/fuzz/corpus/completion
    DEPS smlq_sfw::telemetry
)
# A stream is untrusted twice over: the event framing and each chunk's JSON. The bytes are fed in two halves at every
# split so the fuzzer also explores a line or a sequence cut between reads.
aw_smlq_sfw__add_fuzz_target(llm completion_stream
    SOURCE tests/fuzz/completion_stream_fuzz.cpp
    CORPUS tests/fuzz/corpus/completion_stream
    DEPS smlq_sfw::telemetry
)
