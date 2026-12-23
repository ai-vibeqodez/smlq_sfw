/** @file job_api.cpp ComfyUI's answers, read: the submission's prompt id, the history's three outcomes and their one
    output, the view query, the PNG header, and the four bodies the client sends */

#include "job_api.hpp"

#include "comfy/comfy_client.hpp"

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::infra::comfy {

namespace {

[[nodiscard]] WireRefusal job_fail(std::string message) {
    return WireRefusal{core::ErrorCode::comfy_job_fail, std::move(message)};
}

[[nodiscard]] WireRefusal output_invalid(std::string message) {
    return WireRefusal{core::ErrorCode::comfy_output_invalid, std::move(message)};
}

/* A number field as a whole number that fits int64, or none for anything else: a float — where nlohmann puts a digit
   run too long for either of its integer types, and where a cast to int64 is undefined out of range — an unsigned
   past the maximum, text or null. `is_number_integer()` is true of an unsigned too, so it is asked second. */
[[nodiscard]] std::optional<std::int64_t> read_i64(const nlohmann::json& field) {
    if (field.is_number_unsigned()) {
        const auto value = field.get<std::uint64_t>();
        if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return std::nullopt;
        return static_cast<std::int64_t>(value);
    }
    if (field.is_number_integer()) return field.get<std::int64_t>();
    return std::nullopt;
}

/* A prompt id as it goes into a path: the hex and dashes of a UUID, and nothing that could add a segment, a query or
   a fragment to the request line. */
[[nodiscard]] bool is_prompt_id(std::string_view id) {
    return id.size() >= 8 && id.size() <= 64 && std::ranges::all_of(id, [](char c) {
               const auto byte = static_cast<unsigned char>(c);
               return std::isxdigit(byte) != 0 || c == '-';
           });
}

/* One segment of a path under ComfyUI's output directory: letters, digits, a space and the punctuation ComfyUI's own
   saver writes. No separator, so a segment cannot become two; `..` is refused apart, because it is made of allowed
   characters and is the one name that climbs. */
[[nodiscard]] bool is_path_segment(std::string_view segment) {
    return !segment.empty() && segment.size() <= 255 && segment != ".." && std::ranges::all_of(segment, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return std::isalnum(byte) != 0 || c == ' ' || c == '_' || c == '-' || c == '(' || c == ')' || c == '.';
    });
}

/* A file name of the output directory: one plain segment ending in the saver's extension. */
[[nodiscard]] bool is_output_filename(std::string_view filename) {
    return is_path_segment(filename) && filename.ends_with(".png") && filename.size() > 4;
}

/* A subfolder as ComfyUI's saver reports it: empty, or plain segments joined by slashes. */
[[nodiscard]] bool is_subfolder(std::string_view subfolder) {
    if (subfolder.empty()) return true;
    if (subfolder.size() > 255 || subfolder.starts_with('/') || subfolder.ends_with('/')) return false;
    std::size_t start = 0;
    while (start <= subfolder.size()) {
        const auto end = subfolder.find('/', start);
        if (!is_path_segment(subfolder.substr(start, end == std::string_view::npos ? end : end - start))) return false;
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return true;
}

/* The `images` entry of the saver node: the one image, of type `output`, with a name and a subfolder this client can
   put in a query. The checks are what keep /view — which reads a file out of a directory the server names — from
   being asked for anything but the picture the job made. */
[[nodiscard]] std::expected<OutputFile, WireRefusal> read_output(const nlohmann::json& outputs,
                                                                 std::string_view saver) {
    const auto node = outputs.find(saver);
    if (node == outputs.end() || !node->is_object()) {
        return std::unexpected(output_invalid("the finished job names no output of its saver node"));
    }
    const auto images = node->find("images");
    if (images == node->end() || !images->is_array() || images->size() != 1 || !images->front().is_object()) {
        return std::unexpected(output_invalid("the saver node's output is not exactly one image"));
    }
    const auto& image = images->front();
    const auto type = image.find("type");
    if (type == image.end() || !type->is_string() || type->get<std::string>() != "output") {
        return std::unexpected(output_invalid("the output is not of type output"));
    }
    const auto filename = image.find("filename");
    if (filename == image.end() || !filename->is_string() || !is_output_filename(filename->get<std::string>())) {
        return std::unexpected(output_invalid("the output's file name is not a plain PNG name"));
    }
    OutputFile file{.filename = filename->get<std::string>(), .subfolder = {}};
    if (const auto subfolder = image.find("subfolder"); subfolder != image.end() && subfolder->is_string()) {
        file.subfolder = subfolder->get<std::string>();
    } else if (subfolder != image.end()) {
        return std::unexpected(output_invalid("the output's subfolder is not text"));
    }
    if (!is_subfolder(file.subfolder))
        return std::unexpected(output_invalid("the output's subfolder is not a plain path"));
    return file;
}

} // namespace

std::string percent_encode(std::string_view text) {
    constexpr std::string_view kHex = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(text.size());
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        const bool unreserved = std::isalnum(byte) != 0 || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            encoded.push_back(c);
        } else {
            encoded.push_back('%');
            encoded.push_back(kHex.at(byte >> 4U));
            encoded.push_back(kHex.at(byte & 0x0FU));
        }
    }
    return encoded;
}

std::expected<Submission, WireRefusal> parse_submission(std::string_view body) {
    const auto doc = nlohmann::json::parse(body, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded() || !doc.is_object()) {
        return std::unexpected(job_fail("the submission was answered by no JSON object"));
    }
    const auto id = doc.find("prompt_id");
    if (id == doc.end() || !id->is_string() || !is_prompt_id(id->get<std::string>())) {
        return std::unexpected(job_fail("the submission named no prompt id this client can follow"));
    }
    Submission submission{.prompt_id = id->get<std::string>(), .number = 0};
    if (const auto number = doc.find("number"); number != doc.end()) {
        const auto value = read_i64(*number);
        if (!value) {
            return std::unexpected(
                job_fail("the submission's queue number is not a whole number this client can read"));
        }
        submission.number = *value;
    }
    return submission;
}

std::expected<JobProgress, WireRefusal> parse_history(std::string_view body, std::string_view prompt_id,
                                                      std::string_view saver) {
    const auto doc = nlohmann::json::parse(body, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded() || !doc.is_object()) {
        return std::unexpected(job_fail("the job's history is not a JSON object"));
    }
    /* An empty history is a job that has not finished; one that holds anything but this job's entry is not this
       job's history. */
    const auto entry = doc.find(prompt_id);
    if (entry == doc.end()) {
        if (!doc.empty()) return std::unexpected(job_fail("ComfyUI answered the history of another job"));
        return JobProgress{};
    }
    if (!entry->is_object()) return std::unexpected(job_fail("the job's history entry is not an object"));
    const auto status = entry->find("status");
    if (status == entry->end() || !status->is_object()) {
        return std::unexpected(job_fail("the job's history carries no status"));
    }
    const auto state = status->find("status_str");
    if (state == status->end() || !state->is_string()) {
        return std::unexpected(job_fail("the job's history carries no status name"));
    }
    if (state->get<std::string>() == "error") return JobProgress{.outcome = JobOutcome::failed, .output = {}};
    if (state->get<std::string>() != "success") {
        return std::unexpected(job_fail("the job's history carries a status this client does not read"));
    }
    const auto outputs = entry->find("outputs");
    if (outputs == entry->end() || !outputs->is_object()) {
        return std::unexpected(output_invalid("the finished job names no outputs"));
    }
    auto file = read_output(*outputs, saver);
    if (!file) return std::unexpected(std::move(file.error()));
    return JobProgress{.outcome = JobOutcome::done, .output = std::move(*file)};
}

std::string view_query(const OutputFile& file) {
    return fmt::format("?filename={}&subfolder={}&type=output", percent_encode(file.filename),
                       percent_encode(file.subfolder));
}

std::expected<ImageSize, WireRefusal> check_picture(std::string_view bytes) {
    if (bytes.empty()) return std::unexpected(output_invalid("the output carries no bytes"));
    /* PNG: the eight-byte signature, then the first chunk — its length, the name `IHDR`, and the width and height as
       big-endian words at fixed offsets. */
    constexpr std::array<std::uint8_t, 8> kSignature{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    /* at(), the bounds-safe read: the caller checks the length before any offset is asked for. */
    const auto big_endian = [bytes](std::size_t at) {
        const auto byte = [bytes](std::size_t index) {
            return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes.at(index)));
        };
        return (byte(at) << 24U) | (byte(at + 1) << 16U) | (byte(at + 2) << 8U) | byte(at + 3);
    };
    bool signature = bytes.size() >= 33;
    for (std::size_t i = 0; signature && i < kSignature.size(); ++i) {
        signature = static_cast<unsigned char>(bytes.at(i)) == kSignature.at(i);
    }
    if (!signature || bytes.substr(12, 4) != "IHDR") {
        return std::unexpected(output_invalid("the output is not a PNG"));
    }
    const ImageSize size{.width = big_endian(16), .height = big_endian(20)};
    if (size.width == 0 || size.height == 0) return std::unexpected(output_invalid("the picture has no size"));
    if (size.width > kMaxImageSide || size.height > kMaxImageSide) {
        return std::unexpected(output_invalid(fmt::format("the picture is {}x{}: over the {}x{} ceiling", size.width,
                                                          size.height, kMaxImageSide, kMaxImageSide)));
    }
    return size;
}

std::string submission_body(const nlohmann::json& graph) {
    /* A prompt that is not valid UTF-8 is replaced byte by byte rather than thrown out of a dump: the caller's text
       is the caller's, and the job is refused by the renderer if the text is unusable. */
    return nlohmann::json{{"prompt", graph}, {"client_id", "smlq_sfw"}}.dump(-1, ' ', /*ensure_ascii=*/false,
                                                                             nlohmann::json::error_handler_t::replace);
}

std::string abandon_queue_body(std::string_view prompt_id) {
    return nlohmann::json{{"delete", nlohmann::json::array({prompt_id})}}.dump();
}

std::string abandon_interrupt_body(std::string_view prompt_id) {
    return nlohmann::json{{"prompt_id", prompt_id}}.dump();
}

} // namespace aw::smlq_sfw::infra::comfy
