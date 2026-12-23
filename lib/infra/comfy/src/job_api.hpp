/** @file job_api.hpp The wire's pure half: what ComfyUI answers to a submission and to a history read, the query that
    asks for the job's file, and the file itself — read and checked without a socket */

#ifndef INFRA_COMFY_SRC_JOB_API_HPP
#define INFRA_COMFY_SRC_JOB_API_HPP

/* Private to infra/comfy. Every answer is the server's to write and this client's to distrust: a submission is a
   prompt id only when it is shaped like one, a history entry is taken apart by named fields, and an output is a
    plain PNG under the output directory or it is nothing. Each function answers a value or a refusal that already
    says which of the client's two codes the fault is. */

#include "core/error.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::comfy {

/* Why the wire refused something: the client's code for it and the line that says what was wrong — a field, a rule,
   never a value from the body. */
struct WireRefusal {
    core::ErrorCode code;
    std::string message;
};

/* What POST /prompt answers for an accepted job: the id its history is read under and its place in the queue. */
struct Submission {
    std::string prompt_id;
    std::int64_t number = 0;
};

/* The one file a finished job names: a base name under the output directory, in its subfolder when it names one. */
struct OutputFile {
    std::string filename;
    std::string subfolder;
};

enum class JobOutcome : std::uint8_t { queued, failed, done };

struct JobProgress {
    JobOutcome outcome = JobOutcome::queued;
    /* Read only when the outcome is `done`. */
    OutputFile output;
};

struct ImageSize {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

/* The body of a 2xx POST /prompt: one JSON object whose `prompt_id` is shaped like an id this client can put in a
   path, and whose `number`, when present, is a whole number that fits in int64. Anything else is `comfy_job_fail`: a
   job it cannot name is a job it cannot follow, and a submission it cannot read whole is not one to go on by. */
[[nodiscard]] std::expected<Submission, WireRefusal> parse_submission(std::string_view body);

/* The body of a 2xx GET /history/<prompt_id> for the job `prompt_id`, reading the output of its `saver` node. An
   empty object is a job still queued or running; a `status_str` of `error` is `JobOutcome::failed`; `success` must
   name exactly one image of type `output` with a plain file name and subfolder, or the refusal is
   `comfy_output_invalid`. A body this client cannot read as the job's history is `comfy_job_fail`. */
[[nodiscard]] std::expected<JobProgress, WireRefusal> parse_history(std::string_view body, std::string_view prompt_id,
                                                                    std::string_view saver);

/* The query of GET /view for one output: the file name and the subfolder percent-encoded, the type fixed to
   `output`, so a value from the server cannot add a parameter of its own. */
[[nodiscard]] std::string view_query(const OutputFile& file);

/* Every byte but the unreserved ones of RFC 3986 as `%XX`: what keeps a server-given name from adding a parameter. */
[[nodiscard]] std::string percent_encode(std::string_view text);

/* The downloaded bytes as a picture: not empty, a PNG, and neither side over kMaxImageSide. The width and height are
   read from the file's own header, so the ceiling holds on what came back and not only on what the template asked
   for. A refusal is `comfy_output_invalid`. */
[[nodiscard]] std::expected<ImageSize, WireRefusal> check_picture(std::string_view bytes);

/* The body of POST /prompt: the graph under `prompt`, and the client id ComfyUI routes its socket messages by. */
[[nodiscard]] std::string submission_body(const nlohmann::json& graph);

/* The two bodies that give up a job the client no longer waits for: POST /queue, which drops the id from the pending
   queue, and POST /interrupt, which stops it if it is the one running. A server built before the interrupt took an id
   reads the body as empty and interrupts whatever runs — which, behind this client's one-job gate, is only ever this
   job. */
[[nodiscard]] std::string abandon_queue_body(std::string_view prompt_id);
[[nodiscard]] std::string abandon_interrupt_body(std::string_view prompt_id);

} // namespace aw::smlq_sfw::infra::comfy

#endif // INFRA_COMFY_SRC_JOB_API_HPP
