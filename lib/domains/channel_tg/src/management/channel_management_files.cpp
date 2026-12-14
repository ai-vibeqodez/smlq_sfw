/** @file channel_management_files.cpp The account's own files: a local file of this process's disk put into Telegram's
    file store, and a file Telegram holds fetched back as bytes — each a typed command of the one owner path, bounded by
    the media cap its kind is held to */

#include "management/channel_management.hpp"

#include "management/value_checks.hpp"

#include "core/error.hpp"

#include <fmt/core.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>

namespace aw::smlq_sfw::channel_tg {

namespace {

namespace tasks = aw::tpl::threading::tasks;
namespace channel = aw::smlq_sfw::core::channel;

/* The one type an answer is read as: a request has a returning type of its own, and anything else is a protocol surprise
   this class refuses rather than casts. */
template <typename Result>
[[nodiscard]] const Result* as_result(const td_api::Object& object) {
    if (object.get_id() != Result::ID) return nullptr;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI
    return &static_cast<const Result&>(object);
}

/* An answer of the wrong type is a protocol surprise, under the request's own failure code. */
[[nodiscard]] core::Error shape_error(RequestKind kind, const core::TraceId& trace_id, const td_api::Object& object,
                                      std::int32_t expected) {
    return core::Error{
        request_error_code(kind),
        fmt::format("{} answered with result_id={} instead of {}", request_name(kind), object.get_id(), expected),
        trace_id};
}

/* What the declared kind names in TDLib's store: the file type an upload is stored under, so a later send of the same
   file resolves it from the right place. `unknown` never reaches here — the operation refuses it first. */
[[nodiscard]] td_api::object_ptr<td_api::FileType> file_type_of(channel::MediaKind kind) {
    switch (kind) {
    case channel::MediaKind::photo:
        return td_api::make_object<td_api::fileTypePhoto>();
    case channel::MediaKind::voice:
        return td_api::make_object<td_api::fileTypeVoiceNote>();
    case channel::MediaKind::video:
        return td_api::make_object<td_api::fileTypeVideo>();
    case channel::MediaKind::document:
    case channel::MediaKind::unknown:
        return td_api::make_object<td_api::fileTypeDocument>();
    case channel::MediaKind::sticker:
        return td_api::make_object<td_api::fileTypeSticker>();
    case channel::MediaKind::video_note:
        return td_api::make_object<td_api::fileTypeVideoNote>();
    }
    return td_api::make_object<td_api::fileTypeDocument>();
}

/* The cap a transfer of this kind is held to: `media.max_file_bytes`, and for an image the smaller image cap as well —
   the same number the inbound filter and a photo send use. One file is one transfer's whole budget. */
[[nodiscard]] std::uint64_t transfer_cap(channel::MediaKind kind, std::uint64_t max_file_bytes,
                                         std::uint64_t max_image_bytes) {
    const auto image = kind == channel::MediaKind::photo || kind == channel::MediaKind::sticker;
    return image ? std::min(max_file_bytes, max_image_bytes) : max_file_bytes;
}

/* Telegram's own size of a file: its size, or what it expects when the download has not named one yet. */
[[nodiscard]] std::int64_t file_bytes(const td_api::file& file) {
    return file.size_ >= 0 ? file.size_ : file.expected_size_;
}

/* The bytes of the one local file TDLib wrote: the metadata check happened before the download started and the file's
   own size is checked again here, so a wrong metadata answer cannot make this hold more than the cap. The path is never a
   log line — the caller answers for the transfer and the trace finds it. */
[[nodiscard]] std::expected<std::string, core::Error> read_local(const core::TraceId& trace_id, const std::string& path,
                                                                 std::uint64_t cap) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        return std::unexpected(core::Error{core::ErrorCode::media_transfer_fail,
                                           fmt::format("the downloaded file is unreadable: {}", ec.message()),
                                           trace_id});
    }
    if (size > cap) {
        return std::unexpected(core::Error{
            core::ErrorCode::media_too_large,
            fmt::format("the downloaded file is {} bytes, over the {}-byte transfer cap", size, cap), trace_id});
    }
    std::ifstream in(path, std::ios::binary);
    std::string bytes(size, '\0');
    if (!in.read(bytes.data(), static_cast<std::streamsize>(size))) {
        return std::unexpected(
            core::Error{core::ErrorCode::media_transfer_fail, "the downloaded file could not be read whole", trace_id});
    }
    return bytes;
}

} // namespace

/* ----- the operations themselves: the checks first, then the one request, and no log of the file ----- */

tasks::Task<std::expected<management_answer, core::Error>>
ChannelManagement::upload(core::TraceId trace_id, std::string path, channel::MediaKind kind) {
    if (kind == channel::MediaKind::unknown) {
        co_return value_refused("kind", "a transfer declares what the file is", trace_id);
    }
    const auto cap = transfer_cap(kind, max_file_bytes_, max_image_bytes_);
    auto size = local_file_size(path, cap);
    if (!size) co_return value_refused("file", std::move(size.error()), trace_id);
    /* TDLib reads the local file itself: the bytes never pass through this process, and the path rides in the one
       request. */
    auto answer =
        co_await request(RequestKind::upload_media, trace_id,
                         td_api::make_object<td_api::preliminaryUploadFile>(
                             td_api::make_object<td_api::inputFileLocal>(path), file_type_of(kind), kTransferPriority));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::file>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::upload_media, trace_id, **answer, td_api::file::ID));
    }
    /* One file went into Telegram's store: the size this side checked is what the counter moves by. The handle Telegram
       answered with is not part of the operation's answer — a later send of the same file resolves it from the store. */
    telemetry_->media_transfer(core::MediaTransferDirection::upload, *size);
    co_return management_answer{};
}

tasks::Task<std::expected<core::DownloadedMedia, core::Error>>
ChannelManagement::fetch(core::TraceId trace_id, core::FileId file_id, channel::MediaKind kind) {
    if (file_id <= 0) co_return value_refused("file", "Telegram's file handle is positive", trace_id);
    if (kind == channel::MediaKind::unknown) {
        co_return value_refused("kind", "a transfer declares what the file is", trace_id);
    }
    const auto cap = transfer_cap(kind, max_file_bytes_, max_image_bytes_);
    /* The metadata first: TDLib's own size is what decides whether this is a download at all, and asking for the file
       would start one above the cap. */
    auto meta =
        co_await request(RequestKind::download_file_info, trace_id, td_api::make_object<td_api::getFile>(file_id));
    if (!meta) co_return std::unexpected(std::move(meta.error()));
    const auto* info = as_result<td_api::file>(**meta);
    if (info == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::download_file_info, trace_id, **meta, td_api::file::ID));
    }
    if (std::cmp_greater(file_bytes(*info), cap)) {
        co_return std::unexpected(core::Error{
            core::ErrorCode::media_too_large,
            fmt::format("file_id={} is {} bytes, over the {}-byte transfer cap", file_id, file_bytes(*info), cap),
            trace_id});
    }

    /* The slot exists before the download is asked for, so a completion that beats the suspension is stored in it rather
       than lost. The table is the session's, shared with the read side: one updateFile settles either half's slot. */
    auto wait = downloads_->open(file_id, trace_id, clock_() + kDownloadTimeout);
    auto started = co_await request(RequestKind::management_download, trace_id,
                                    td_api::make_object<td_api::downloadFile>(file_id, kTransferPriority, 0, 0, false));
    if (!started) {
        downloads_->drop(wait);
        co_return std::unexpected(std::move(started.error()));
    }
    const auto* file = as_result<td_api::file>(**started);
    if (file == nullptr) {
        downloads_->drop(wait);
        co_return std::unexpected(shape_error(RequestKind::management_download, trace_id, **started, td_api::file::ID));
    }
    std::string path;
    if (file->local_ != nullptr && file->local_->is_downloading_completed_ && !file->local_->path_.empty()) {
        /* Already in TDLib's cache: there is nothing to wait for. */
        downloads_->drop(wait);
        path = file->local_->path_;
    } else {
        auto completed = co_await wait;
        if (!completed) co_return std::unexpected(std::move(completed.error()));
        path = std::move(*completed);
    }

    auto bytes = read_local(trace_id, path, cap);
    if (!bytes) co_return std::unexpected(std::move(bytes.error()));
    co_return core::DownloadedMedia{
        .file_id = file_id, .size_bytes = static_cast<std::uint64_t>(bytes->size()), .bytes = std::move(*bytes)};
}

tasks::Task<std::expected<management_answer, core::Error>>
ChannelManagement::download(core::TraceId trace_id, core::FileId file_id, channel::MediaKind kind) {
    auto fetched = co_await fetch(trace_id, file_id, kind);
    if (!fetched) co_return std::unexpected(std::move(fetched.error()));
    /* The operation moved these bytes: one direction's counter, by what the completed transfer read. A failure moves it
       by nothing, and a replay's read-back is the row's answer, not a second transfer — the method counts the gate's own
       action only, which is why this wrapper exists. */
    telemetry_->media_transfer(core::MediaTransferDirection::download, fetched->size_bytes);
    co_return management_answer{std::move(*fetched)};
}

/* ----- the command path: the method fixes the operation and the account's own target, as the profile's three do ----- */

tasks::Task<core::ManagementResponse> ChannelManagement::upload_media(core::UploadMediaCommand call) {
    auto command = std::move(call.command);
    command.op = core::ManagementOp::upload_media;
    /* The target is the account itself, which the method fixes: a transfer acts on the owner's Telegram session, and the
       local path is its payload — in no row and in no line. */
    command.target = core::ManagementTarget{.kind = core::ManagementTarget::Kind::profile, .id = 0};
    const auto trace = command.trace_id;
    const auto kind = call.kind;
    auto path = std::move(call.path);
    co_return co_await gate_->run(std::move(command),
                                  [this, &trace, &path, kind] { return upload(trace, path, kind); });
}

tasks::Task<core::ManagementResponse> ChannelManagement::download_media(core::DownloadMediaCommand call) {
    auto command = std::move(call.command);
    command.op = core::ManagementOp::download_media;
    /* The same account's own target, and the handle the command names is the transfer's payload: the fetch checks it
       before anything is asked of TDLib. */
    command.target = core::ManagementTarget{.kind = core::ManagementTarget::Kind::profile, .id = 0};
    const auto trace = command.trace_id;
    const auto file_id = call.file_id;
    const auto kind = call.kind;
    auto answer = co_await gate_->run(std::move(command),
                                      [this, &trace, file_id, kind] { return download(trace, file_id, kind); });
    if (answer.status != core::ManagementStatus::applied) co_return answer;
    if (!answer.media.has_value()) {
        /* A replay of a recorded key: the transfer ran once, and the file is fetched again — TDLib's own copy serves it
           when it still has it — because a row holds a status and not the bytes the first call answered with. Nothing is
           recorded twice: the row is what the first call wrote. */
        auto again = co_await fetch(trace, file_id, kind);
        if (!again) {
            answer.status = core::ManagementStatus::failed;
            answer.code = std::string{core::Error{again.error().code, ""}.code_name()};
            co_return answer;
        }
        answer.media = std::move(*again);
    }
    co_return answer;
}

} // namespace aw::smlq_sfw::channel_tg
