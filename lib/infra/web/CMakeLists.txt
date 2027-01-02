# The web source behind core::web::IWebContentSource (docs/EVENT_FLOW.md § A web document): one public HTTPS address —
# a page the model or the operator names, or a feed the operator configured — to bounded, sanitized documents over the
# shared HTTP transport, with the address rule at every hop and the two caps at the extraction boundary. It reports
# through telemetry and leaves the process through infra/http.
aw_smlq_sfw__add_domain(web
    SOURCES
        src/feed.cpp
        src/html_text.cpp
        src/web_content_source.cpp
    TEST_SOURCES
        tests/feed_test.cpp
        tests/html_text_test.cpp
        tests/web_content_source_test.cpp
        tests/web_url_test.cpp
    DEPS
        smlq_sfw::core
        smlq_sfw::http
        aw::aw_tpl
    PRIVATE_DEPS
        smlq_sfw::telemetry
        smlq_sfw::build_info
        fmt::fmt
)

# A public site's page is untrusted: whatever markup it answers must come back as a document or a refusal, never as an
# exception or a bad read. The targets exist only under SMLQ_FUZZ (the clang-22-libstdcxx-fuzz preset); see
# docs/FUZZING.md.
aw_smlq_sfw__add_fuzz_target(web html
    SOURCE tests/fuzz/web_html_fuzz.cpp
    CORPUS tests/fuzz/corpus/web_html
)
# A feed is untrusted the same way: its XML, read whole, must come back as its items or a refusal.
aw_smlq_sfw__add_fuzz_target(web feed
    SOURCE tests/fuzz/web_feed_fuzz.cpp
    CORPUS tests/fuzz/corpus/web_feed
)
