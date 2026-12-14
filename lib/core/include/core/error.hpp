/** @file error.hpp ErrorCode enum, Error struct, std::expected */

#ifndef CORE_ERROR_HPP
#define CORE_ERROR_HPP

#include <string>
#include <string_view>
#include <utility>

#include "core/types.hpp"

namespace aw::smlq_sfw::core {

enum class ErrorCode : std::uint16_t {
    success = 0,

    // Channel errors (1xx)
    channel_auth_fail = 100,
    channel_connection_fail = 101,
    channel_filter_rejected = 102,
    channel_rate_limit = 103,
    channel_send_fail = 104,
    /* A read-only query could not be answered: TDLib refused it, the session was gone before it was sent, or the
       implementation's own deadline passed. The caller is a tool, so the model reads an error result instead. */
    channel_query_fail = 105,
    /* A management call refused on permission: the sender is not `telegram.husband_user_id`, so no operation of
       RULE-ACCESS-08 runs for it — one `Warn`, `permission_denied_total` and no request to Telegram — or a membership
       change the chat's own administration declined, which is the row's code and moves that counter not at all. */
    permission_denied = 106,
    /* A destructive or privileged management operation arrived without its second step. One confirmation is opened and
       answered with its nonce instead — nothing is executed, and the operation's audit row is not claimed until the
       confirmed call. */
    confirmation_required = 107,
    /* A confirmation nonce that is not open: past its expiry, already consumed, or never issued. The operation does not
       run and the owner commands it again; the audit row is not claimed. */
    confirmation_expired = 108,

    // Bus errors (2xx)
    bus_handler_fail = 200,
    bus_publish_fail = 201,

    // LLM errors (3xx)
    llm_unavailable = 300,
    llm_timeout = 301,
    llm_invalid_response = 302,
    llm_rate_limited = 303,
    /* The resolved embedding provider answers with a vector whose size is not its configured dimension: the model is
       not the one being served, and comparing its vectors with the stored ones would be meaningless. */
    embedding_dimension_mismatch = 304,
    /* One of a streamed reply's own three deadlines ended it — no first chunk within 30 s, 20 s of silence, 120 s in
       total — which are the stream's and not the buffered call's 45 s (docs/LLM.md § Streaming). Never retried: text
       that already streamed cannot be taken back. */
    llm_stream_timeout = 305,

    // Storage errors (4xx)
    storage_unavailable = 400,
    storage_query_fail = 401,
    memory_db_busy = 402,
    memory_schema_error = 403,
    /* A fact's confidence, or `facts_for`'s floor, outside 0..1: the store refuses it before any statement runs,
       never clamps it, so a caller's arithmetic error is visible instead of silently stored. */
    fact_confidence_invalid = 404,
    /* A Telegram JSON export the importer cannot read as one: absent, unreadable, not JSON, or with no chats at all.
       A single malformed message is quarantined inside a successful import, never this error. */
    memory_import_invalid = 405,
    /* The deferred-turn queue could not be written or read: the sleep gate logs one Warn and answers the message now
       rather than losing it, and the schedule tick keeps the row for its next pass. Neither path fails a turn. */
    deferred_turn_store_failed = 406,
    /* A chat already holds kMaxNotesPerChat notes: the save is refused before the row is written, so the bound is
       enforced by the store rather than by a caller's arithmetic. The note text is never in the message. */
    note_limit_reached = 407,
    /* A note that is not 1..2,000 code points: empty or over its ceiling, refused before any statement runs, never
       truncated and never logged. The tool of the notes phase checks the same bound; this is the store's own. */
    note_text_invalid = 408,
    /* A row of the management audit store or of its pending confirmations could not be written or read: the channel
       answers the operation as failed, so a destructive call never runs past an audit write it could not make. */
    management_store_failed = 409,

    // Brain errors (5xx)
    brain_processing_fail = 501,
    /* The approved personality cannot be read: no version stored, or a read that failed. The reply path answers
       `llm.system_prompt` with no examples and logs a Warn, so this code never fails a reply. */
    personality_data_unavailable = 502,
    /* A stored mood row this build cannot use: a read that failed, or a component that is non-finite or outside its
       bound. The mood engine answers the neutral baseline with one Warn, so this code never fails a reply. */
    mood_state_invalid = 503,
    /* A proactive moment the bounds refused after the policy had let it through: the chat's cooldown or its daily
       budget, or the shared quiet hours. The intent is suppressed for that occurrence — recorded and never retried —
       so neither code fails the run. */
    proactive_rate_limited = 504,
    proactive_quiet_hours = 505,
    /* A stored contact-attitude row this build cannot use: a read that failed, or a component that is non-finite or
       outside its bound. The attitude engine answers the baseline — a stranger — with one Warn, so this code never
       fails a reply. */
    attitude_state_invalid = 506,

    // Config errors (6xx)
    config_read_fail = 600,
    config_parse_fail = 601,
    config_invalid = 602,
    /* A reload of the running configuration was refused: the edited file failed load_config_file()'s read, parse or
       validation, so the running configuration stays exactly as it was. The message names the setting, never its
       value. */
    config_reload_failed = 603,

    // Tool errors (7xx)
    /* The model named a tool this build does not register. An error result it reads and corrects from, never a failed
       turn. */
    tool_unknown = 700,
    /* The call's arguments are not a JSON object: likewise an error result, and the provider never runs. A field's
       type, key set and range are the tool's own check, beside this gate. */
    tool_arguments_invalid = 701,
    /* The per-call deadline passed before the provider answered. The executor cut the wait; the turn goes on. */
    tool_timeout = 702,
    /* The provider could not run: it threw, or the thing behind it — the channel, the network — is unavailable. */
    tool_unavailable = 703,
    /* The loop's own bounds stopped the turn before a text reply: `llm.tools.max_rounds` generations, or the 90 s a
       message may spend on tools. The reply path publishes the fixed fallback; nothing was refused by a tool. */
    tool_rounds_exceeded = 704,
    /* The model asked for more calls in one round than the loop executes (four). The extra calls are answered with
       this error result and never run. */
    tool_calls_exceeded = 705,
    /* A call named a chat or a user outside the turn's scope — anything but the triggering chat and its sender. The
       executor's one guard refuses it before any provider runs, so no query and no command reaches a chat the message
       did not come from (RULE-ACCESS-09); the management path of RULE-ACCESS-08 answers with the same code. An error
       result the model reads, never a failed turn. */
    invalid_operation = 706,

    // HTTP transport errors (8xx)
    /* No HTTP response arrived: DNS, connect, reset, or a libcurl option the process refused. What that means for a
       caller is the caller's — the LLM adapter answers `llm_unavailable`, the transcriber `transcription_fail`, the
       describer `vision_fail` — because
       `infra/http` serves both and speaks for neither. */
    http_unavailable = 800,
    /* A deadline ended the call before the response did: likewise the caller's to classify, and never retried by the
       transport, which has no retry policy at all. */
    http_timeout = 801,
    /* The response body crossed the request's `max_body_bytes`: the transport stopped reading and none of the body is
       returned. A caller that expected a document knows the page was over its cap rather than the connection lost. */
    http_body_too_large = 802,

    // Media errors (9xx)
    /* A file Telegram reports above the cap the session downloads under — the larger of `media.max_file_bytes` and
       `media.max_image_bytes`: the download is refused before it starts, so this process never holds more than the cap
       the filter admitted (RULE-CHAT-13, RULE-CHAT-14). */
    media_too_large = 900,
    /* A download that could not produce the file: TDLib refused the request, stopped without completing, or the local
       read failed. The path is never in the message. */
    media_download_fail = 901,
    /* The transcriber could not answer: no HTTP response, a non-2xx status, or a body that is not one JSON object with
       a text. The audio bytes and the transcript are never in the message. */
    transcription_fail = 902,
    /* The describer could not answer: no HTTP response, a non-2xx status, or a body that is not one completion with a
       text. The image bytes, the prompt and the description are never in the message. */
    vision_fail = 903,
    /* An image the describer will not take as it is: no bytes, or a mime the request cannot name; or a speech request
       the synthesizer will not speak: no text, text past `voice.max_chars`, an empty voice or one with a control
       byte, a speed outside 0.5-2.0. Refused before any request is made, so it is a failure of the input, not of the
       service behind it. */
    media_unsupported = 904,
    /* The image generator yielded no picture: the workflow template could not be read or is not admitted, the
       submission was refused or got no answer, ComfyUI reported the job failed, or the finished file could not be
       written. The prompt, the workflow and the bytes are never in the message. */
    comfy_job_fail = 905,
    /* A finished job whose output this client will not take: an output entry that names no image of type `output`, a
       file name or subfolder that is not a plain path, a download that failed, or bytes that are not a PNG of at most
       1024×1024 pixels. Refused before anything is written. */
    comfy_output_invalid = 906,
    /* A job at an external service outlived its deadline — the image generator's ten minutes, its queue wait included.
       The job is cancelled and purged at the service where it supports that, and nothing is retried. */
    external_timeout = 907,
    /* A generated picture the photo tool's acceptance check refused on the job's last attempt: the picture was made
       and described, and no description of it was judged the character. Nothing is sent; the next picture is a new
       request. The prompt, the description and the verdict's text are never in the message. */
    photo_rejected = 908,
    /* The synthesizer could not speak a request: no connection to the speech service, a frame this client could not
       read, an error event, audio of a shape it does not take, no audio at all, a read that outlived its deadline,
       or an OGG/Opus container that failed its own check. The synthesized text is never in the message. A request
       the client refuses before any connection — empty, too long, an unknown voice, a speed outside 0.5-2.0 — is
       `media_unsupported`. */
    tts_synthesis_fail = 909,
    /* The speech cache could not do its part: the service's version was not had, an entry could not be read or was
        not a container, or a note could not be written. It is the code of one `Warn` and never of a returned error —
        the note is then synthesized or sent uncached. The text and the audio are never in the message. */
    tts_cache_error = 910,

    // Web errors (91x)
    /* A page the web source makes no document of: an address that is not public HTTPS, a redirect off HTTPS, a body
       over `web.max_body_bytes`, text over the extraction cap, a page that is not UTF-8, or one with nothing to keep.
       Refused whole — never cut — before anything is stored, counted as `WEB_CONTENT_REJECTED` with one Warn, and
       never retried. The page itself is never in the message. */
    web_content_rejected = 911,
    /* A fetch that could not be answered: no HTTP response, the `web.fetch_timeout_sec` deadline, a status outside
       2xx, or a redirect chain that would not end. Counted as `WEB_FETCH_FAIL` with one Warn; never a retried job. */
    web_fetch_fail = 912,
    /* A management transfer that failed: TDLib refused the upload or the download request, the local file could not be
       read, or the downloaded copy is over the operation's own cap. The path and the bytes are never in the message; a
       file Telegram reports over the cap before anything is transferred is `media_too_large`, the same refusal an
       inbound download gets. */
    media_transfer_fail = 913,

    // MCP errors (92x)
    /* A configured MCP server could not be reached or could not initialize or list: no response, a status outside
       2xx, or an answer this build cannot use during initialize/list. One Warn names the server and the code; no
       failure fails the start, the channel or a reply. */
    mcp_unavailable = 920,
    /* A tool call outlived its server's `call_timeout`. The call's failure is an error result the model reads, never
       a failed turn. */
    mcp_timeout = 921,
    /* A tool call's answer was not the JSON-RPC response this build asked for: invalid JSON, a wrong id, an error
       object or a malformed result. The server's own words are never in the message. */
    mcp_protocol_error = 922,
    /* A call named a tool the server's last successful list did not contain: refused before any request. */
    mcp_tool_unknown = 923,
};

/* The one failure value of every std::expected-returning contract and of every terminal ChannelErrorEvent: a
   stable code a caller can branch on, the message a log shows, and the trace the failure belongs to (empty only
   where no request is behind it — start-up, parsing a file). Logged at Error or above before it is returned. */
class Error {
public:
    ErrorCode code;
    std::string message;
    TraceId trace_id;

    /* The parameters cannot reuse the member names: GCC's -Wshadow flags a constructor parameter that hides a
       field, and this header is in every translation unit. */
    Error(ErrorCode error_code, std::string text, TraceId trace = TraceId{})
        : code(error_code),
          message(std::move(text)),
          trace_id(std::move(trace)) {}

    [[nodiscard]] std::string_view code_name() const noexcept;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_ERROR_HPP
