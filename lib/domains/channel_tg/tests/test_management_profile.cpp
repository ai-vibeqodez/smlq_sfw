/** @file test_management_profile.cpp The profile half of the owner-command path: the username and the bio, the photo
    upload, and the values refused before the request — over the real receive loop and the fake TDLib */

/* RULE-ACCESS-08's profile operations, over the session's own path: every case starts a coroutine of the channel's
   management half, scripts what TDLib answers, and reads what the caller and the audit store got. What the cases pin is
   the operation, not the plumbing: one TDLib request, one audit row naming the profile, the value refused before
   anything is sent, and the value in no line the channel wrote. */

#include "fixtures/fixture.hpp"
#include "fixtures/scratch_dir.hpp"

#include "core/channel/management.hpp"

#include <catch2/catch_test_macros.hpp>

#include <spdlog/common.h>
#include <td/telegram/td_api.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace core = aw::smlq_sfw::core;
namespace td_api = td::td_api;

namespace {

using channel_tg_test::Fixture;
using channel_tg_test::kHusband;
using channel_tg_test::kWait;
using channel_tg_test::LogCapture;
using channel_tg_test::ScratchDir;

/* The values every case changes the profile to; the refused ones are the cases' own. */
constexpr std::string_view kUsername = "smlq_ann";
constexpr std::string_view kBio = "a bio with no line feed";

/* The trace every case drives its operation under: a fresh string per use, so nothing is initialised at static time. */
core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(1);
}

/* A command for one profile operation: the owner's, one key, the nonce on the second call. The target is deliberately a
   user — a method fixes the account's own profile itself, so a caller cannot point the write at somebody else. */
core::ManagementCommand command(core::ManagementOp op, std::string key, std::string nonce = {}) {
    return core::ManagementCommand{.trace_id = trace(),
                                   .actor = kHusband,
                                   .op = op,
                                   .target =
                                       core::ManagementTarget{.kind = core::ManagementTarget::Kind::user, .id = 0},
                                   .idempotency_key = std::move(key),
                                   .confirmation_nonce = std::move(nonce)};
}

core::SetUsernameCommand username_command(std::string key, std::string value = std::string{kUsername},
                                          std::string nonce = {}) {
    return core::SetUsernameCommand{.command =
                                        command(core::ManagementOp::set_username, std::move(key), std::move(nonce)),
                                    .username = std::move(value)};
}

core::SetBioCommand bio_command(std::string key, std::string value = std::string{kBio}, std::string nonce = {}) {
    return core::SetBioCommand{.command = command(core::ManagementOp::set_bio, std::move(key), std::move(nonce)),
                               .bio = std::move(value)};
}

core::SetProfilePhotoCommand photo_command(std::string path, std::string key, std::string nonce = {}) {
    return core::SetProfilePhotoCommand{
        .command = command(core::ManagementOp::set_profile_photo, std::move(key), std::move(nonce)),
        .path = std::move(path)};
}

/* No line the channel wrote carries `text`: the redaction rule of the profile's values, applied to the log the fixture
   captured. */
bool no_line_carries(const LogCapture& logs, std::string_view text) {
    return std::ranges::none_of(logs.lines(), [text](const std::string& line) { return line.contains(text); });
}

} // namespace

/* A username and a bio are the account's own face, so both are privileged: one call opens the confirmation and sends
   nothing, the one carrying the nonce sends the one request, and the row names the profile — never the value. */
TEST_CASE("channel_tg: the username and the bio change on a confirmed owner command",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    auto opening = f.management->set_username(username_command("cmd:username"));
    const auto asked = opening.result();
    REQUIRE(asked.status == core::ManagementStatus::refused);
    REQUIRE(asked.code == "confirmation_required");
    REQUIRE(f.count_sent(td_api::setUsername::ID) == 0);
    REQUIRE(f.audit->rows.empty());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto username_nonce = asked.confirmation->nonce;

    auto changing =
        f.management->set_username(username_command("cmd:username", std::string{kUsername}, username_nonce));
    REQUIRE(f.td->wait_for_function(td_api::setUsername::ID, kWait));
    f.td->respond<td_api::setUsername>(td_api::make_object<td_api::ok>());
    const auto changed = changing.result();
    REQUIRE(changed.status == core::ManagementStatus::applied);
    REQUIRE(changed.code.empty());
    /* The one request carries the value; the row names the operation, the account's own profile and the nonce. */
    REQUIRE(f.td->with_request<td_api::setUsername>(
        [](const td_api::setUsername& request) { return request.username_ == kUsername; }));
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::set_username);
    REQUIRE(f.audit->rows.at(0).target.kind == core::ManagementTarget::Kind::profile);
    REQUIRE(f.audit->rows.at(0).target.id == 0);
    REQUIRE(f.audit->rows.at(0).confirmation_id == username_nonce);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::applied);

    /* The bio takes the same path — a method of its own, so one operation cannot stand for another. */
    auto bio_opening = f.management->set_bio(bio_command("cmd:bio"));
    const auto bio_asked = bio_opening.result();
    REQUIRE(bio_asked.code == "confirmation_required");
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto bio_nonce = bio_asked.confirmation->nonce;
    auto writing = f.management->set_bio(bio_command("cmd:bio", std::string{kBio}, bio_nonce));
    REQUIRE(f.td->wait_for_function(td_api::setBio::ID, kWait));
    f.td->respond<td_api::setBio>(td_api::make_object<td_api::ok>());
    REQUIRE(writing.result().status == core::ManagementStatus::applied);
    REQUIRE(f.td->with_request<td_api::setBio>([](const td_api::setBio& request) { return request.bio_ == kBio; }));
    REQUIRE(f.audit->rows.size() == 2);
    REQUIRE(f.audit->rows.at(1).op == core::ManagementOp::set_bio);
    REQUIRE(f.audit->rows.at(1).target.kind == core::ManagementTarget::Kind::profile);
    REQUIRE(f.audit->rows.at(1).confirmation_id == bio_nonce);
    REQUIRE(f.audit->rows.at(1).status == core::AuditStatus::applied);

    /* The metric counts each operation once, under the profile's bounded labels. */
    const auto events = f.telemetry->management();
    REQUIRE(events.size() == 4);
    REQUIRE(events.at(0).first == core::ManagementOp::set_username);
    REQUIRE(events.at(0).second == core::ManagementStatus::refused);
    REQUIRE(events.at(1).first == core::ManagementOp::set_username);
    REQUIRE(events.at(1).second == core::ManagementStatus::applied);
    REQUIRE(events.at(2).first == core::ManagementOp::set_bio);
    REQUIRE(events.at(2).second == core::ManagementStatus::refused);
    REQUIRE(events.at(3).first == core::ManagementOp::set_bio);
    REQUIRE(events.at(3).second == core::ManagementStatus::applied);

    /* The values are in the requests and in no line the channel wrote — not the confirmation's, not the applied one. */
    REQUIRE(no_line_carries(logs, kUsername));
    REQUIRE(no_line_carries(logs, kBio));

    /* And a profile change from anybody but the owner is denied before anything is stored or sent. */
    auto stranger = username_command("cmd:stranger");
    stranger.command.actor = channel_tg_test::kFriend;
    const auto denied = f.management->set_username(std::move(stranger)).result();
    REQUIRE(denied.status == core::ManagementStatus::denied);
    REQUIRE(denied.code == "permission_denied");
    REQUIRE(f.telemetry->permission_denied_count() == 1);
    REQUIRE(f.audit->rows.size() == 2);
}

/* A profile photo is one upload of one checked file: the same cap a photo send is held to, TDLib's own one request
   uploading it, and neither the path nor a byte of it in a line. */
TEST_CASE("channel_tg: the profile photo is one upload of one checked file",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    const ScratchDir dir{"smlq_channel_tg_profile_photo"};
    Fixture f;

    const auto file = dir.write("avatar.png", 2048);
    auto opening = f.management->set_profile_photo(photo_command(file.string(), "cmd:photo"));
    const auto asked = opening.result();
    REQUIRE(asked.status == core::ManagementStatus::refused);
    REQUIRE(asked.code == "confirmation_required");
    REQUIRE(f.count_sent(td_api::setProfilePhoto::ID) == 0);
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = asked.confirmation->nonce;

    auto setting = f.management->set_profile_photo(photo_command(file.string(), "cmd:photo", nonce));
    REQUIRE(f.td->wait_for_function(td_api::setProfilePhoto::ID, kWait));
    f.td->respond<td_api::setProfilePhoto>(td_api::make_object<td_api::ok>());
    REQUIRE(setting.result().status == core::ManagementStatus::applied);

    /* One request, one static photo, the local file the command named — and the main photo, not the public one. */
    REQUIRE(f.td->with_request<td_api::setProfilePhoto>([&](const td_api::setProfilePhoto& request) {
        if (request.photo_ == nullptr || request.photo_->get_id() != td_api::inputChatPhotoStatic::ID) return false;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was checked
        const auto& photo = static_cast<const td_api::inputChatPhotoStatic&>(*request.photo_);
        if (photo.photo_ == nullptr || photo.photo_->get_id() != td_api::inputFileLocal::ID) return false;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — the id was checked above
        const auto& local = static_cast<const td_api::inputFileLocal&>(*photo.photo_);
        return local.path_ == file.string() && !request.is_public_;
    }));
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::set_profile_photo);
    REQUIRE(f.audit->rows.at(0).target.kind == core::ManagementTarget::Kind::profile);
    REQUIRE(f.audit->rows.at(0).confirmation_id == nonce);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::applied);

    /* Redaction: the file the process read is not a fact the log holds, by its name or its path. */
    REQUIRE(no_line_carries(logs, file.filename().string()));
    REQUIRE(no_line_carries(logs, file.string()));
}

/* A value Telegram would refuse is refused here first: `invalid_operation` before anything is built or sent, one Warn
   naming the field and never the value, and one row recording the failed operation. */
TEST_CASE("channel_tg: an invalid profile value is refused before the request and audited once",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    const ScratchDir dir{"smlq_channel_tg_profile_refused"};
    Fixture f;

    /* A username Telegram's rule does not allow: one hyphen, and the field — never the string — is what the line says. */
    const std::string bad_username = "in-valid";
    auto username_opening = f.management->set_username(username_command("cmd:bad-username", bad_username));
    const auto username_asked = username_opening.result();
    REQUIRE(username_asked.code == "confirmation_required");
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto username_nonce = username_asked.confirmation->nonce;
    auto username_call = f.management->set_username(username_command("cmd:bad-username", bad_username, username_nonce));
    const auto username_answer = username_call.result();
    REQUIRE(username_answer.status == core::ManagementStatus::failed);
    REQUIRE(username_answer.code == "invalid_operation");
    REQUIRE(f.count_sent(td_api::setUsername::ID) == 0);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "field=username").empty());
    REQUIRE(no_line_carries(logs, bad_username));

    /* A bio past Telegram's bound: the same refusal, one row, and no request. */
    const std::string bad_bio(core::kMaxBioLength + 1, 'z');
    auto bio_opening = f.management->set_bio(bio_command("cmd:bad-bio", bad_bio));
    const auto bio_asked = bio_opening.result();
    REQUIRE(bio_asked.code == "confirmation_required");
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto bio_nonce = bio_asked.confirmation->nonce;
    auto bio_call = f.management->set_bio(bio_command("cmd:bad-bio", bad_bio, bio_nonce));
    const auto bio_answer = bio_call.result();
    REQUIRE(bio_answer.status == core::ManagementStatus::failed);
    REQUIRE(bio_answer.code == "invalid_operation");
    REQUIRE(f.count_sent(td_api::setBio::ID) == 0);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "field=bio").empty());
    REQUIRE(no_line_carries(logs, bad_bio));

    /* A photo whose file does not exist: refused by the same check a photo send makes, before TDLib is asked. */
    const auto missing = dir.missing("absent.png");
    auto photo_opening = f.management->set_profile_photo(photo_command(missing, "cmd:bad-photo"));
    const auto photo_asked = photo_opening.result();
    REQUIRE(photo_asked.code == "confirmation_required");
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto photo_nonce = photo_asked.confirmation->nonce;
    auto photo_call = f.management->set_profile_photo(photo_command(missing, "cmd:bad-photo", photo_nonce));
    const auto photo_answer = photo_call.result();
    REQUIRE(photo_answer.status == core::ManagementStatus::failed);
    REQUIRE(photo_answer.code == "invalid_operation");
    REQUIRE(f.count_sent(td_api::setProfilePhoto::ID) == 0);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "field=photo").empty());
    REQUIRE(no_line_carries(logs, "absent.png"));

    /* Three refusals, three failed rows — and the profile they named was never touched. */
    REQUIRE(f.audit->rows.size() == 3);
    for (const auto& row : f.audit->rows) {
        REQUIRE(row.status == core::AuditStatus::failed);
        REQUIRE(row.code == "invalid_operation");
        REQUIRE(row.target.kind == core::ManagementTarget::Kind::profile);
    }
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::set_username);
    REQUIRE(f.audit->rows.at(1).op == core::ManagementOp::set_bio);
    REQUIRE(f.audit->rows.at(2).op == core::ManagementOp::set_profile_photo);
    REQUIRE(f.telemetry->management().size() == 6);
}
