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
