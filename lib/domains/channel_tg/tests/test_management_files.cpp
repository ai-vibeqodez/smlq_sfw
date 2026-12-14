/** @file test_management_files.cpp The account's own files through the owner-command path: a local file put into
    Telegram's store and a file Telegram holds fetched back as bytes — over the real receive loop and the fake TDLib */

/* RULE-ACCESS-08's two transfers, over the session's own path: every case starts a coroutine of the channel's management
   half, scripts what TDLib answers, and reads what the caller, the audit store and the counters got. What the cases pin is
   the operation: one TDLib request each, one audit row naming the file, the cap checked before anything moves, a failure
   reported once and never retried, and a recorded key that cannot store one file twice. */

#include "fixtures/fixture.hpp"

#include "core/channel/management.hpp"

#include <catch2/catch_test_macros.hpp>

#include <spdlog/common.h>
#include <td/telegram/td_api.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace td_api = td::td_api;

namespace {

using channel_tg_test::Fixture;
using channel_tg_test::kHusband;
using channel_tg_test::kWait;
using channel_tg_test::LogCapture;

/* The handle every download case names: Telegram's own file id, and not a path. */
constexpr core::FileId kFile = 5002;

/* The trace every case drives its operation under: a fresh string per use, so nothing is initialised at static time. */
core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(1);
}

/* One upload of a local file. The method fixes its target at the account's own (`profile:0`), as the profile's three do,
   so the command the caller builds carries no target of its own. */
core::UploadMediaCommand upload_command(std::string key, std::string path, core::channel::MediaKind kind) {
    return core::UploadMediaCommand{.command = core::ManagementCommand{.trace_id = trace(),
                                                                       .actor = kHusband,
                                                                       .op = core::ManagementOp::upload_media,
                                                                       .target = {},
                                                                       .trigger_chat_id = 0,
                                                                       .idempotency_key = std::move(key),
                                                                       .confirmation_nonce = {}},
                                    .path = std::move(path),
                                    .kind = kind};
}

/* One download of the file Telegram holds under `file_id`: the handle is the command's own argument, and the target is
   the account itself. */
core::DownloadMediaCommand download_command(std::string key, core::FileId file_id, core::channel::MediaKind kind) {
    return core::DownloadMediaCommand{.command = core::ManagementCommand{.trace_id = trace(),
                                                                         .actor = kHusband,
                                                                         .op = core::ManagementOp::download_media,
                                                                         .target = {},
                                                                         .trigger_chat_id = 0,
                                                                         .idempotency_key = std::move(key),
                                                                         .confirmation_nonce = {}},
                                      .file_id = file_id,
                                      .kind = kind};
}

/* A file on this test's own disk, written with the given bytes and removed when the case ends. TDLib's fake never reads
   it: the upload's validation does, and so does the download's read of the file TDLib wrote. */
struct ScratchFile {
    std::filesystem::path path;

    ScratchFile(const std::string& name, const std::string& content)
        : path(std::filesystem::temp_directory_path() / (name + "-" + core::make_random_trace_id_fn()())) {
        std::ofstream(path, std::ios::binary) << content;
    }

    ~ScratchFile() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    ScratchFile(const ScratchFile&) = delete;
    ScratchFile& operator=(const ScratchFile&) = delete;
    ScratchFile(ScratchFile&&) = delete;
    ScratchFile& operator=(ScratchFile&&) = delete;
};

/* A file as TDLib describes it: the size it knows, and its local copy in either state. */
td_api::object_ptr<td_api::file> make_file(std::int32_t id, std::int64_t size, std::string path = {},
                                           bool completed = false) {
    auto file = td_api::make_object<td_api::file>();
    file->id_ = id;
    file->size_ = size;
    file->expected_size_ = size;
    file->local_ = td_api::make_object<td_api::localFile>(std::move(path), true, false, !completed, completed, 0,
                                                          completed ? size : 0, completed ? size : 0);
    file->remote_ = td_api::make_object<td_api::remoteFile>("remote", "unique", false, true, size);
    return file;
}

/* No line the channel wrote carries `text`: the redaction rule a path and a file's bytes are held to. */
bool no_line_carries(const LogCapture& logs, std::string_view text) {
    return std::ranges::none_of(logs.lines(), [text](const std::string& line) { return line.contains(text); });
}

} // namespace

/* The round trip: a file of this process's disk goes into Telegram's store under its declared kind, and a file Telegram
   holds comes back as the bytes the caller asked for — one request each, one row each, one counter per direction. */
TEST_CASE("channel_tg: a file goes into Telegram's store and comes back as bytes",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    const std::string content = "document-bytes";
    const ScratchFile file("smlq_channel_tg_upload", content);
    auto uploading = f.management->upload_media(
        upload_command("cmd:upload", file.path.string(), core::channel::MediaKind::document));
    /* The one request names the local file, so TDLib reads it itself, and the kind it is stored under. */
    REQUIRE(f.td->wait_for_function(td_api::preliminaryUploadFile::ID, kWait));
    REQUIRE(f.td->with_request<td_api::preliminaryUploadFile>([](const td_api::preliminaryUploadFile& request) {
        if (request.file_ == nullptr || request.file_->get_id() != td_api::inputFileLocal::ID) return false;
        if (request.file_type_ == nullptr || request.file_type_->get_id() != td_api::fileTypeDocument::ID) return false;
        return request.priority_ == 16;
    }));
    f.td->respond<td_api::preliminaryUploadFile>(make_file(5001, static_cast<std::int64_t>(content.size())));
    const auto uploaded = uploading.result();
    REQUIRE(uploaded.status == core::ManagementStatus::applied);
    REQUIRE(uploaded.code.empty());
    /* The answer is the command path's status: Telegram's handle of the stored file is not part of it. */
    REQUIRE_FALSE(uploaded.media.has_value());
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::upload_media);
    /* The account's own target: the file's path is the payload and is in no row. */
    REQUIRE(f.audit->rows.at(0).target.kind == core::ManagementTarget::Kind::profile);
    REQUIRE(f.audit->rows.at(0).target.id == 0);
    REQUIRE(f.audit->rows.at(0).confirmation_id.empty());
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::applied);

    /* The download: the metadata first, then the transfer, and the completed file's bytes are the answer. */
    const std::string held = "the file Telegram held";
    const ScratchFile local("smlq_channel_tg_download", held);
    auto downloading =
        f.management->download_media(download_command("cmd:download", kFile, core::channel::MediaKind::document));
    REQUIRE(f.td->wait_for_function(td_api::getFile::ID, kWait));
    REQUIRE(
        f.td->with_request<td_api::getFile>([](const td_api::getFile& request) { return request.file_id_ == kFile; }));
    f.td->respond<td_api::getFile>(make_file(kFile, static_cast<std::int64_t>(held.size())));
    REQUIRE(f.td->wait_for_function(td_api::downloadFile::ID, kWait));
    REQUIRE(f.td->with_request<td_api::downloadFile>([](const td_api::downloadFile& request) {
        return request.file_id_ == kFile && request.offset_ == 0 && request.limit_ == 0 && !request.synchronous_;
    }));
    /* TDLib already holds the whole file, which is the download's own answer to the request. */
    f.td->respond<td_api::downloadFile>(
        make_file(kFile, static_cast<std::int64_t>(held.size()), local.path.string(), true));
    const auto downloaded = downloading.result();
    REQUIRE(downloaded.status == core::ManagementStatus::applied);
    REQUIRE(downloaded.media.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto media = *downloaded.media;
    REQUIRE(media.file_id == kFile);
    REQUIRE(media.size_bytes == held.size());
    REQUIRE(media.bytes == held);
    REQUIRE(f.audit->rows.size() == 2);
    REQUIRE(f.audit->rows.at(1).op == core::ManagementOp::download_media);
    REQUIRE(f.audit->rows.at(1).target.kind == core::ManagementTarget::Kind::profile);
    REQUIRE(f.audit->rows.at(1).target.id == 0);
    REQUIRE(f.audit->rows.at(1).status == core::AuditStatus::applied);

    /* One counter per direction, by the bytes each moved: the upload's checked file and the download's read bytes. */
    const auto transfers = f.telemetry->transfers();
    REQUIRE(transfers.size() == 2);
    REQUIRE(transfers.at(0).first == core::MediaTransferDirection::upload);
    REQUIRE(transfers.at(0).second == content.size());
    REQUIRE(transfers.at(1).first == core::MediaTransferDirection::download);
    REQUIRE(transfers.at(1).second == held.size());
    /* Both are the account's own operations, so they are counted there and not in the message family. */
    REQUIRE(f.telemetry->management().size() == 2);
    REQUIRE(f.telemetry->management().at(0).first == core::ManagementOp::upload_media);
    REQUIRE(f.telemetry->management().at(1).first == core::ManagementOp::download_media);

    /* Neither the file's path nor its bytes is in any line the channel wrote. */
    REQUIRE(no_line_carries(logs, content));
    REQUIRE(no_line_carries(logs, held));
    REQUIRE(no_line_carries(logs, file.path.string()));
    REQUIRE(no_line_carries(logs, local.path.string()));
}

/* The caps are checked before anything moves: an over-cap upload is refused before the request, and an over-cap download
   before the download starts — never cut or truncated after it. */
TEST_CASE("channel_tg: a file over the transfer's cap is refused before anything moves",
          "[channel_tg][management][RULE-ACCESS-08]") {
    core::MediaConfig media;
    media.max_file_bytes = 8;
    media.max_image_bytes = 8;
    Fixture f{media};

    /* Nine bytes, one over the cap: refused, audited as a failed operation, and no request follows. */
    const ScratchFile big("smlq_channel_tg_too_big", "nine-byte");
    const auto refused =
        f.management->upload_media(upload_command("cmd:big", big.path.string(), core::channel::MediaKind::document))
            .result();
    REQUIRE(refused.status == core::ManagementStatus::failed);
    REQUIRE(refused.code == "invalid_operation");
    REQUIRE(f.count_sent(td_api::preliminaryUploadFile::ID) == 0);
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::failed);
    REQUIRE(f.audit->rows.at(0).code == "invalid_operation");

    /* The metadata says the file is over the cap: nothing is downloaded, and the answer names the cap's own code. */
    auto downloading =
        f.management->download_media(download_command("cmd:big-download", kFile, core::channel::MediaKind::document));
    REQUIRE(f.td->wait_for_function(td_api::getFile::ID, kWait));
    f.td->respond<td_api::getFile>(make_file(kFile, 9));
    const auto over = downloading.result();
    REQUIRE(over.status == core::ManagementStatus::failed);
    REQUIRE(over.code == "media_too_large");
    REQUIRE_FALSE(over.media.has_value());
    REQUIRE(f.count_sent(td_api::downloadFile::ID) == 0);
    REQUIRE(f.audit->rows.size() == 2);
    REQUIRE(f.audit->rows.at(1).code == "media_too_large");
    /* Neither attempt moved a byte. */
    REQUIRE(f.telemetry->transfers().empty());
}

/* A download TDLib stops is one failed operation with one line and no second attempt: the transfer is not retried here,
   the owner commands it again with its own key. */
TEST_CASE("channel_tg: a download that stops is reported once and not retried",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    auto downloading =
        f.management->download_media(download_command("cmd:stop", kFile, core::channel::MediaKind::document));
    REQUIRE(f.td->wait_for_function(td_api::getFile::ID, kWait));
    f.td->respond<td_api::getFile>(make_file(kFile, 8));
    REQUIRE(f.td->wait_for_function(td_api::downloadFile::ID, kWait));
    f.td->respond<td_api::downloadFile>(make_file(kFile, 8));
    /* Running, then stopped without the file: the table saw it run, so this is its failure. */
    f.td->push_update(td_api::make_object<td_api::updateFile>(make_file(kFile, 8)));
    auto stopped = make_file(kFile, 8);
    stopped->local_->is_downloading_active_ = false;
    f.td->push_update(td_api::make_object<td_api::updateFile>(std::move(stopped)));

    const auto answer = downloading.result();
    REQUIRE(answer.status == core::ManagementStatus::failed);
    REQUIRE(answer.code == "media_download_fail");
    REQUIRE_FALSE(answer.media.has_value());
    /* One failed row, one failed operation, and the one download request — the failure is the transfer's, not a retry's. */
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::failed);
    REQUIRE(f.audit->rows.at(0).code == "media_download_fail");
    REQUIRE(f.count_sent(td_api::downloadFile::ID) == 1);
    REQUIRE(f.telemetry->transfers().empty());
    /* The one line the failure gets: the gate's, naming the operation and its code. */
    const auto failed_lines = std::ranges::count_if(logs.lines(), [](const std::string& line) {
        return line.starts_with("[warning] ") && line.contains("management failed");
    });
    REQUIRE(failed_lines == 1);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "management failed").empty());
}

/* A recorded key answers from its row and stores the file once: the retry of an upload whose outcome is unknown cannot
   put the same file into Telegram's store a second time. */
TEST_CASE("channel_tg: a retried upload stores the file once", "[channel_tg][management][RULE-ACCESS-08]") {
    Fixture f;

    const ScratchFile file("smlq_channel_tg_once", "one file");
    auto uploading =
        f.management->upload_media(upload_command("cmd:once", file.path.string(), core::channel::MediaKind::document));
    REQUIRE(f.td->wait_for_function(td_api::preliminaryUploadFile::ID, kWait));
    f.td->respond<td_api::preliminaryUploadFile>(make_file(5003, 8));
    REQUIRE(uploading.result().status == core::ManagementStatus::applied);

    /* The same key again: the row answers with its own status, and nothing is uploaded a second time. */
    const auto again =
        f.management->upload_media(upload_command("cmd:once", file.path.string(), core::channel::MediaKind::document))
            .result();
    REQUIRE(again.status == core::ManagementStatus::applied);
    REQUIRE_FALSE(again.media.has_value());
    REQUIRE(f.count_sent(td_api::preliminaryUploadFile::ID) == 1);
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.telemetry->transfers().size() == 1);
}

/* A retried download answers the recorded status and reads the same file back from TDLib's own copy — the row holds a
   status, not the bytes — and the read-back is not a second transfer for the counter. */
TEST_CASE("channel_tg: a retried download answers the file it already fetched",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Fixture f;

    const std::string held = "kept in TDLib's store";
    const ScratchFile local("smlq_channel_tg_replay", held);
    auto downloading =
        f.management->download_media(download_command("cmd:replay", kFile, core::channel::MediaKind::document));
    REQUIRE(f.td->wait_for_function(td_api::getFile::ID, kWait));
    f.td->respond<td_api::getFile>(make_file(kFile, static_cast<std::int64_t>(held.size())));
    REQUIRE(f.td->wait_for_function(td_api::downloadFile::ID, kWait));
    f.td->respond<td_api::downloadFile>(
        make_file(kFile, static_cast<std::int64_t>(held.size()), local.path.string(), true));
    const auto first = downloading.result();
    REQUIRE(first.status == core::ManagementStatus::applied);
    REQUIRE(first.media.has_value());

    /* The same key again: the gate answers from the row, and the file is fetched again — the completion is TDLib's, so
       no byte is transferred a second time. */
    auto replaying =
        f.management->download_media(download_command("cmd:replay", kFile, core::channel::MediaKind::document));
    REQUIRE(f.td->wait_for_function(td_api::getFile::ID, kWait, 2));
    f.td->respond<td_api::getFile>(make_file(kFile, static_cast<std::int64_t>(held.size()), local.path.string(), true));
    REQUIRE(f.td->wait_for_function(td_api::downloadFile::ID, kWait, 2));
    f.td->respond<td_api::downloadFile>(
        make_file(kFile, static_cast<std::int64_t>(held.size()), local.path.string(), true));
    const auto replayed = replaying.result();
    REQUIRE(replayed.status == core::ManagementStatus::applied);
    REQUIRE(replayed.media.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    REQUIRE(replayed.media->bytes == held);
    /* One row, and one transfer's worth of bytes: the read-back is the row's answer, not another operation. */
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.telemetry->transfers().size() == 1);
}
