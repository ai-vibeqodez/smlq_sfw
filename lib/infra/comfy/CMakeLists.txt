# The ComfyUI client behind core::image::IImageGenerator (docs/LLM.md § Drawing: the image generator): a versioned
# workflow template read from the shared volume and checked against an allowlist, a job submitted, polled and its one
# output downloaded, checked and written. It leaves the process through infra/http and reports through telemetry.
aw_smlq_sfw__add_domain(comfy
    SOURCES
        src/comfy_client.cpp
        src/comfy_files.cpp
        src/job_api.cpp
        src/job_gate.cpp
        src/workflow.cpp
    TEST_SOURCES
        tests/comfy_caps_test.cpp
        tests/comfy_test.cpp
        tests/job_api_test.cpp
        tests/job_gate_test.cpp
        tests/workflow_test.cpp
    DEPS
        smlq_sfw::core
        smlq_sfw::http
        aw::aw_tpl
    PRIVATE_DEPS
        smlq_sfw::telemetry
        smlq_sfw::platform
        nlohmann_json::nlohmann_json
        fmt::fmt
)

# Two untrusted documents reach parsers of this module: a template from a volume another process writes, and the job's
# answers from the server. Either must come back as a refusal, never as an exception or an unchecked read. The targets
# exist only under SMLQ_FUZZ (the clang-22-libstdcxx-fuzz preset); see docs/FUZZING.md.
aw_smlq_sfw__add_fuzz_target(comfy workflow
    SOURCE tests/fuzz/comfy_workflow_fuzz.cpp
    CORPUS tests/fuzz/corpus/comfy_workflow
)
# The three answers a job reads: the submission, the history and the file itself. The file's parser reads its first
# 33 bytes, so the input needs no room to grow.
aw_smlq_sfw__add_fuzz_target(comfy job
    SOURCE tests/fuzz/comfy_job_fuzz.cpp
    CORPUS tests/fuzz/corpus/comfy_job
    MAX_LEN 4096
)
