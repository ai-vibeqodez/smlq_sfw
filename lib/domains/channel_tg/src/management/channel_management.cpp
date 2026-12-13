/** @file channel_management.cpp The contacts, the block list and the profile: the reads that change nothing and the
    writes that go through the one command path, each one bounded TDLib request over the session's slot table */

#include "management/channel_management.hpp"

#include "outbound/outbound_photo.hpp"
#include "queries/chat_meta.hpp"

#include "core/error.hpp"
#include "telemetry/logger.hpp"

#include <fmt/core.h>

#include <algorithm>
#include <cctype>
#include <expected>
#include <optional>
#include <string_view>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::channel_tg {

namespace {

namespace tasks = aw::tpl::threading::tasks;
namespace channel = aw::smlq_sfw::core::channel;

/* The one type an answer is read as: a request has a returning type of its own, and anything else is a protocol
   surprise this class refuses rather than casts. */
template <typename Result>
[[nodiscard]] const Result* as_result(const td_api::Object& object) {
    if (object.get_id() != Result::ID) return nullptr;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI
    return &static_cast<const Result&>(object);
}

/* One failed read, and its one log line: the trace, the request and the code — never a phone number, a name or an
   answer's text. A write's failure is logged by the command path that answers for it, so it does not come here. */
[[nodiscard]] std::unexpected<core::Error> read_failed(RequestKind kind, core::Error error) {
    tel::Error("channel_tg: management read failed trace_id={} request={} error_code={} ({}): {}", error.trace_id,
               request_name(kind), static_cast<int>(error.code), error.code_name(), error.message);
    return std::unexpected(std::move(error));
}

/* An answer of the wrong type is a protocol surprise, under the code the request means: a read's query failure, a
   write's own. */
[[nodiscard]] core::Error shape_error(RequestKind kind, const core::TraceId& trace_id, const td_api::Object& object,
                                      std::int32_t expected) {
    return core::Error{
        request_error_code(kind),
        fmt::format("{} answered with result_id={} instead of {}", request_name(kind), object.get_id(), expected),
        trace_id};
}

/* A failure the session's slot table settled by itself — a deadline, a session that ended — carries the table's own
   `channel_query_fail`. For a write that is the wrong name: the operation did not happen, which is its own failure code,
   the one its audit row records. A refusal TDLib stated keeps its code, the 429's rate limit included. */
[[nodiscard]] core::Error as_operation_error(core::Error error, RequestKind kind) {
    if (error.code != core::ErrorCode::channel_query_fail) return error;
    return core::Error{request_error_code(kind), std::move(error.message), error.trace_id};
}

/* One contact as an answer reports it: the id and the names, and whether the account holds a number for them — never the
   number itself. */
[[nodiscard]] core::ContactInfo contact_of(const td_api::user& user) {
    core::ContactInfo info;
    info.user_id = user.id_;
    info.first_name = user.first_name_;
    info.last_name = user.last_name_;
    if (user.usernames_ != nullptr && !user.usernames_->active_usernames_.empty()) {
        info.username = user.usernames_->active_usernames_.front();
    }
    info.has_phone_number = !user.phone_number_.empty();
    return info;
}

/* What an add or an import hands TDLib: the number and the names, in the one request that owns them — TDLib's own
   record copies them, so nothing here needs a moved-from command field. */
[[nodiscard]] td_api::object_ptr<td_api::importedContact> imported_contact_of(const core::ContactDraft& draft) {
    return td_api::make_object<td_api::importedContact>(draft.phone_number, draft.first_name, draft.last_name, nullptr);
}

/* A profile value Telegram would refuse, refused here first: `invalid_operation` before one TDLib object is built, and
   one Warn that names the field — the operator's one question is which of the three values was wrong. The value itself
   is never in that line, in the answer or in the row. */
[[nodiscard]] std::unexpected<core::Error> value_refused(std::string_view field, std::string reason,
                                                         const core::TraceId& trace_id) {
    tel::Warn("channel_tg: management value refused trace_id={} field={} code={} — {}", trace_id, field,
              core::Error{core::ErrorCode::invalid_operation, ""}.code_name(), reason);
    return std::unexpected(
        core::Error{core::ErrorCode::invalid_operation, fmt::format("{} — {}", field, reason), trace_id});
}

/* Telegram's own rule for a username, checked before anything is sent: 5 to 32 ASCII letters, digits or underscores,
   and the first character is not a digit. The refusal says what the rule is and never what the value was. */
[[nodiscard]] std::optional<std::string> username_problem(const std::string& username) {
    if (username.size() < core::kMinUsernameLength || username.size() > core::kMaxUsernameLength) {
        return fmt::format("Telegram wants {} to {} characters", core::kMinUsernameLength, core::kMaxUsernameLength);
    }
    const auto usable = [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return std::isalnum(byte) != 0 || byte == '_';
    };
    if (!std::ranges::all_of(username, usable)) return std::string{"only letters, digits and _ are allowed"};
    if (std::isdigit(static_cast<unsigned char>(username.front())) != 0) {
        return std::string{"it cannot start with a digit"};
    }
    return std::nullopt;
}

/* A bio's length as Telegram counts it — code points, the way every cap of this build counts characters, so a Russian
   bio is not refused for being two bytes a character — and its one shape rule, no line feed. */
[[nodiscard]] std::optional<std::string> bio_problem(const std::string& bio) {
    const auto points = static_cast<std::size_t>(
        std::ranges::count_if(bio, [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
    if (points > core::kMaxBioLength) {
        return fmt::format("Telegram wants at most {} characters", core::kMaxBioLength);
    }
    if (bio.find_first_of("\r\n") != std::string::npos) return std::string{"a bio carries no line feed"};
    return std::nullopt;
}

/* The profile's target is the account's own, id 0, and the method fixes it with its operation: the operation writes the
   profile the command is about, so a caller cannot point one at a user it does not own. */
core::ManagementCommand profile_command(core::ManagementCommand command, core::ManagementOp op) {
    command.op = op;
    command.target = core::ManagementTarget{.kind = core::ManagementTarget::Kind::profile, .id = 0};
    return command;
}

} // namespace

ChannelManagement::ChannelManagement(std::shared_ptr<ConfirmationGate> gate, send_fn send, clock_fn clock,
                                     std::shared_ptr<PendingQueries> slots, std::uint64_t max_photo_bytes)
    : gate_(std::move(gate)),
      slots_(std::move(slots)),
      transport_(std::move(send)),
      clock_(std::move(clock)),
      max_photo_bytes_(max_photo_bytes) {}

/* ----- the reads ----- */

tasks::Task<std::expected<core::ContactInfo, core::Error>> ChannelManagement::get_user(core::TraceId trace_id,
                                                                                       core::UserId user_id) {
    auto answer = co_await request(RequestKind::get_user, trace_id, td_api::make_object<td_api::getUser>(user_id));
    if (!answer) co_return read_failed(RequestKind::get_user, std::move(answer.error()));
    const auto* user = as_result<td_api::user>(**answer);
    if (user == nullptr) {
        co_return read_failed(RequestKind::get_user,
                              shape_error(RequestKind::get_user, trace_id, **answer, td_api::user::ID));
    }
    if (user->id_ != user_id) {
        co_return read_failed(RequestKind::get_user,
                              core::Error{core::ErrorCode::channel_query_fail,
                                          fmt::format("getUser answered user_id={} for user_id={}", user->id_, user_id),
                                          trace_id});
    }
    co_return contact_of(*user);
}

tasks::Task<std::expected<channel::ChatInfo, core::Error>> ChannelManagement::get_chat(core::TraceId trace_id,
                                                                                       core::ChatId chat_id) {
    auto answer = co_await request(RequestKind::chat_info, trace_id, td_api::make_object<td_api::getChat>(chat_id));
    if (!answer) co_return read_failed(RequestKind::chat_info, std::move(answer.error()));
    const auto* chat = as_result<td_api::chat>(**answer);
    if (chat == nullptr) {
        co_return read_failed(RequestKind::chat_info,
                              shape_error(RequestKind::chat_info, trace_id, **answer, td_api::chat::ID));
    }
    if (chat->id_ != chat_id) {
        co_return read_failed(RequestKind::chat_info,
                              core::Error{core::ErrorCode::channel_query_fail,
                                          fmt::format("getChat answered chat_id={} for chat_id={}", chat->id_, chat_id),
                                          trace_id});
    }
    co_return chat_info_of(*chat);
}

tasks::Task<std::expected<std::vector<core::ContactInfo>, core::Error>>
ChannelManagement::get_contacts(core::TraceId trace_id) {
    auto answer = co_await request(RequestKind::get_contacts, trace_id, td_api::make_object<td_api::getContacts>());
    if (!answer) co_return read_failed(RequestKind::get_contacts, std::move(answer.error()));
    const auto* listed = as_result<td_api::users>(**answer);
    if (listed == nullptr) {
        co_return read_failed(RequestKind::get_contacts,
                              shape_error(RequestKind::get_contacts, trace_id, **answer, td_api::users::ID));
    }
    /* Built from this answer alone, in Telegram's order and at most kMaxContacts: nothing an earlier answer said
       survives, and each id is named by one getUser — the contact's record is Telegram's, never a row kept here. */
    std::vector<core::ContactInfo> contacts;
    contacts.reserve(std::min(listed->user_ids_.size(), core::kMaxContacts));
    for (const auto user_id : listed->user_ids_) {
        if (contacts.size() >= core::kMaxContacts) break;
        auto info = co_await get_user(trace_id, user_id);
        if (!info) co_return std::unexpected(std::move(info.error()));
        contacts.push_back(std::move(*info));
    }
    co_return contacts;
}

/* ----- the writes: the operation's own request, run only once the command path admitted it ----- */

tasks::Task<std::expected<void, core::Error>> ChannelManagement::add(core::TraceId trace_id, core::UserId user_id,
                                                                     core::ContactDraft contact) {
    auto answer =
        co_await request(RequestKind::add_contact, trace_id,
                         td_api::make_object<td_api::addContact>(user_id, imported_contact_of(contact), false));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::ok>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::add_contact, trace_id, **answer, td_api::ok::ID));
    }
    co_return std::expected<void, core::Error>{};
}

tasks::Task<std::expected<void, core::Error>> ChannelManagement::remove(core::TraceId trace_id, core::UserId user_id) {
    td_api::array<td_api::int53> ids;
    ids.push_back(user_id);
    auto answer = co_await request(RequestKind::delete_contacts, trace_id,
                                   td_api::make_object<td_api::removeContacts>(std::move(ids)));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::ok>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::delete_contacts, trace_id, **answer, td_api::ok::ID));
    }
    co_return std::expected<void, core::Error>{};
}

tasks::Task<std::expected<void, core::Error>> ChannelManagement::import(core::TraceId trace_id,
                                                                        std::vector<core::ContactDraft> contacts) {
    /* The one bound the command's own fields cannot carry: an import writes 1..kMaxContacts records, and a list outside
       that is refused before one TDLib object is built — audited as the failed operation it was. */
    if (contacts.empty() || contacts.size() > core::kMaxContacts) {
        co_return std::unexpected(core::Error{
            core::ErrorCode::invalid_operation,
            fmt::format("{} contact(s) — an import writes 1..{}", contacts.size(), core::kMaxContacts), trace_id});
    }
    td_api::array<td_api::object_ptr<td_api::importedContact>> imported;
    imported.reserve(contacts.size());
    for (const auto& contact : contacts)
        imported.push_back(imported_contact_of(contact));
    auto answer = co_await request(RequestKind::import_contacts, trace_id,
                                   td_api::make_object<td_api::importContacts>(std::move(imported)));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    /* The resolved ids are not carried out of here: applying is the operation, and a command that needs the contact
       list asks get_contacts, which answers it as Telegram now holds it. */
    if (as_result<td_api::importedContacts>(**answer) == nullptr) {
        co_return std::unexpected(
            shape_error(RequestKind::import_contacts, trace_id, **answer, td_api::importedContacts::ID));
    }
    co_return std::expected<void, core::Error>{};
}

tasks::Task<std::expected<void, core::Error>> ChannelManagement::set_blocked(core::TraceId trace_id,
                                                                             core::UserId user_id, bool blocked) {
    const auto kind = blocked ? RequestKind::block_sender : RequestKind::unblock_sender;
    /* TDLib's own block list, which is the account's: a null list is "not blocked", so an unblock is the same request
       with nothing in it. */
    td_api::object_ptr<td_api::BlockList> list;
    if (blocked) list = td_api::make_object<td_api::blockListMain>();
    auto answer = co_await request(kind, trace_id,
                                   td_api::make_object<td_api::setMessageSenderBlockList>(
                                       td_api::make_object<td_api::messageSenderUser>(user_id), std::move(list)));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::ok>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(kind, trace_id, **answer, td_api::ok::ID));
    }
    co_return std::expected<void, core::Error>{};
}

/* ----- the profile: a value checked here first, then the one request Telegram changes it with ----- */

tasks::Task<std::expected<void, core::Error>> ChannelManagement::rename(core::TraceId trace_id, std::string username) {
    if (auto problem = username_problem(username); problem.has_value()) {
        co_return value_refused("username", std::move(*problem), trace_id);
    }
    auto answer = co_await request(RequestKind::set_username, trace_id,
                                   td_api::make_object<td_api::setUsername>(std::move(username)));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::ok>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::set_username, trace_id, **answer, td_api::ok::ID));
    }
    co_return std::expected<void, core::Error>{};
}

tasks::Task<std::expected<void, core::Error>> ChannelManagement::write_bio(core::TraceId trace_id, std::string bio) {
    if (auto problem = bio_problem(bio); problem.has_value()) {
        co_return value_refused("bio", std::move(*problem), trace_id);
    }
    /* An empty bio is the valid request that clears it: TDLib's setBio is 0..bio_length_max characters. */
    auto answer = co_await request(RequestKind::set_bio, trace_id, td_api::make_object<td_api::setBio>(std::move(bio)));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::ok>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::set_bio, trace_id, **answer, td_api::ok::ID));
    }
    co_return std::expected<void, core::Error>{};
}

tasks::Task<std::expected<void, core::Error>> ChannelManagement::upload_photo(core::TraceId trace_id,
                                                                              std::string path) {
    /* The same check a photo send makes, on the same cap: one local file, a regular one, under
       media.max_image_bytes. TDLib uploads it in this one request and reads its dimensions itself, so nothing of the
       file — its bytes, its size, its path — is held or logged here. */
    const auto file = validate_photo_file(path, max_photo_bytes_);
    if (!file) co_return value_refused("photo", std::string{photo_rejection_reason(file.error())}, trace_id);
    /* `is_public` is false: the owner asked for the account's profile photo, not for a second one shown past the
       privacy settings the main photo is hidden by. */
    auto photo = td_api::make_object<td_api::inputChatPhotoStatic>(td_api::make_object<td_api::inputFileLocal>(path));
    auto answer = co_await request(RequestKind::set_profile_photo, trace_id,
                                   td_api::make_object<td_api::setProfilePhoto>(std::move(photo), false));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::ok>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::set_profile_photo, trace_id, **answer, td_api::ok::ID));
    }
    co_return std::expected<void, core::Error>{};
}

/* ----- the command path: a write is only run through the gate, and the method fixes its operation ----- */

/* Each action is a closure over this frame's own locals, which are alive for as long as the gate awaits it: the trace
   and the command's payload are named by reference there, because a closure that copied a phone number or a trace into a
   std::function would need a copy that may throw. The copy into the operation itself is made where it is needed. */
tasks::Task<core::ManagementResponse> ChannelManagement::add_contact(core::AddContactCommand call) {
    auto command = std::move(call.command);
    command.op = core::ManagementOp::add_contact;
    const auto trace = command.trace_id;
    const auto user_id = command.target.id;
    auto contact = std::move(call.contact);
    co_return co_await gate_->run(std::move(command),
                                  [this, &trace, user_id, &contact] { return add(trace, user_id, contact); });
}

tasks::Task<core::ManagementResponse> ChannelManagement::delete_contacts(core::ManagementCommand call) {
    call.op = core::ManagementOp::delete_contacts;
    const auto trace = call.trace_id;
    const auto user_id = call.target.id;
    co_return co_await gate_->run(std::move(call), [this, &trace, user_id] { return remove(trace, user_id); });
}

tasks::Task<core::ManagementResponse> ChannelManagement::import_contacts(core::ImportContactsCommand call) {
    auto command = std::move(call.command);
    command.op = core::ManagementOp::import_contacts;
    const auto trace = command.trace_id;
    auto contacts = std::move(call.contacts);
    co_return co_await gate_->run(std::move(command), [this, &trace, &contacts] { return import(trace, contacts); });
}

tasks::Task<core::ManagementResponse> ChannelManagement::block(core::ManagementCommand call) {
    call.op = core::ManagementOp::block;
    const auto trace = call.trace_id;
    const auto user_id = call.target.id;
    co_return co_await gate_->run(std::move(call),
                                  [this, &trace, user_id] { return set_blocked(trace, user_id, true); });
}

tasks::Task<core::ManagementResponse> ChannelManagement::unblock(core::ManagementCommand call) {
    call.op = core::ManagementOp::unblock;
    const auto trace = call.trace_id;
    const auto user_id = call.target.id;
    co_return co_await gate_->run(std::move(call),
                                  [this, &trace, user_id] { return set_blocked(trace, user_id, false); });
}

/* The profile's three: the method fixes the operation and the account's own target, so a caller cannot turn one of them
   into another operation or point it at somebody else. */
tasks::Task<core::ManagementResponse> ChannelManagement::set_username(core::SetUsernameCommand call) {
    auto command = profile_command(std::move(call.command), core::ManagementOp::set_username);
    const auto trace = command.trace_id;
    auto username = std::move(call.username);
    co_return co_await gate_->run(std::move(command), [this, &trace, &username] { return rename(trace, username); });
}

tasks::Task<core::ManagementResponse> ChannelManagement::set_bio(core::SetBioCommand call) {
    auto command = profile_command(std::move(call.command), core::ManagementOp::set_bio);
    const auto trace = command.trace_id;
    auto bio = std::move(call.bio);
    co_return co_await gate_->run(std::move(command), [this, &trace, &bio] { return write_bio(trace, bio); });
}

tasks::Task<core::ManagementResponse> ChannelManagement::set_profile_photo(core::SetProfilePhotoCommand call) {
    auto command = profile_command(std::move(call.command), core::ManagementOp::set_profile_photo);
    const auto trace = command.trace_id;
    auto path = std::move(call.path);
    co_return co_await gate_->run(std::move(command), [this, &trace, &path] { return upload_photo(trace, path); });
}

/* ----- the request and the session's half ----- */

tasks::Task<PendingQueries::Answer> ChannelManagement::request(RequestKind kind, core::TraceId trace_id,
                                                               td_api::object_ptr<td_api::Function> function) {
    /* The slot exists before the request is sent, so an answer that beats the suspension is stored rather than seen as
       an answer to nothing. */
    auto wait = slots_->open(kind, trace_id, clock_() + kAnswerTimeout);
    const auto slot = wait.id();
    if (!send(kind, trace_id, slot, std::move(function))) {
        slots_->drop(slot);
        co_return std::unexpected(core::Error{
            request_error_code(kind), fmt::format("{} was not sent — no live session", request_name(kind)), trace_id});
    }
    auto answer = co_await wait;
    if (!answer) co_return std::unexpected(as_operation_error(std::move(answer.error()), kind));
    co_return std::move(answer);
}

bool ChannelManagement::send(RequestKind kind, const core::TraceId& trace_id, std::uint64_t slot,
                             td_api::object_ptr<td_api::Function> function) {
    std::scoped_lock lock(gate_mutex_);
    if (!transport_) return false;
    return transport_(kind, trace_id, slot, std::move(function));
}

void ChannelManagement::close() {
    std::scoped_lock lock(gate_mutex_);
    transport_ = nullptr;
}

} // namespace aw::smlq_sfw::channel_tg
