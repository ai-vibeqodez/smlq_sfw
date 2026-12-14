/** @file request_tracker.hpp RequestKind's tables and the bounded request table: registered before send, taken
    before apply */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_REQUEST_TRACKER_HPP
#define CHANNEL_TG_SRC_REQUEST_TRACKER_HPP

#include "auth/credential.hpp"
#include "requests/inflight_sends.hpp"

#include "core/error.hpp"
#include "core/types.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string_view>

namespace aw::smlq_sfw::channel_tg {

/* What a request to TDLib is for. Every request is remembered by query id under this, with the chat and trace it
   belongs to, so its answer is attributed to what was asked — never guessed from the type of what came back, which
   would hand the first future call that also answers `user` or `users` the own id or the allowlist. */
enum class RequestKind : std::uint8_t {
    authorization_state, /* getAuthorizationState: the kickstart */
    parameters,          /* setTdlibParameters */
    qr_code,             /* requestQrCodeAuthentication */
    phone_number,        /* setAuthenticationPhoneNumber, when telegram.phone is set */
    code,                /* checkAuthenticationCode */
    password,            /* checkAuthenticationPassword */
    me,                  /* getMe */
    contacts,            /* getContacts */
    send_message,        /* sendMessage */
    /* sendMessage with an inputMessagePhoto: TDLib's one request uploads the file and sends it. Named for the command
       it carries, so a refused photo is told from a refused text in the log. */
    send_photo,
    /* sendMessage with an inputMessageVoiceNote: the same one request, for a note the channel wrote to its outbox. */
    send_voice,
    typing,        /* sendChatAction */
    view_messages, /* viewMessages */
    reaction,      /* setMessageReactions */
    proxy_add,     /* addProxy, enabled */
    proxy_disable, /* disableProxy: no proxy is configured */
    close,         /* close: the end of stop(), answered by authorizationStateClosed */
    /* The read side: a query's request, answered by the coroutine that asked (IChannelQueries, queries/). */
    list_chats,      /* getChats */
    chat_info,       /* getChat */
    chat_history,    /* getChatHistory */
    search_messages, /* searchChatMessages */
    search_chats,    /* searchChats */
    /* The media read: the file's metadata, then the download whose bytes arrive through updateFile. */
    file_info, /* getFile */
    download,  /* downloadFile */
    /* The owner-command path's requests (RULE-ACCESS-08, management/): the contact reads and the writes that change the
       account's contact list or its block list. Every one of them is a coroutine's, answered through the read side's
       slot table, and a management request is never fire-and-forget: the operation's audit row is only finished once its
       answer is in. */
    get_user,        /* getUser */
    get_contacts,    /* getContacts — the read half; the roster's own load stays `contacts` */
    add_contact,     /* addContact */
    delete_contacts, /* removeContacts */
    import_contacts, /* importContacts */
    block_sender,    /* setMessageSenderBlockList with blockListMain */
    unblock_sender,  /* setMessageSenderBlockList with no block list */
    /* The profile's three, one TDLib request each: the value — a username, a bio, a file path — rides in the request and
       in nothing this build records. */
    set_username,      /* setUsername */
    set_bio,           /* setBio */
    set_profile_photo, /* setProfilePhoto with a local file */
    /* The message operations' five, likewise coroutine-answered: the chat and the message ids are the row's, a text is
       the request's alone. `management_send` is the owner's own send, apart from the reply path's `send_message` — it
       answers the coroutine that asked, where a reply is fire-and-forget and tracked by `inflight_sends_`. */
    pin_message,       /* pinChatMessage */
    delete_messages,   /* deleteMessages */
    edit_message_text, /* editMessageText */
    forward_messages,  /* forwardMessages */
    management_send,   /* sendMessage, awaited by its operation */
    /* The two transfers', likewise coroutine-answered: a local file put into Telegram's store, and a file Telegram
       holds — its metadata, then the download itself. `preliminaryUploadFile` is TDLib 1.8.71's name for the upload
       the documents call uploadFile. */
    upload_media,        /* preliminaryUploadFile */
    download_file_info,  /* getFile — a transfer's metadata, apart from the read side's `file_info` */
    management_download, /* downloadFile */
    /* The Groups phase's four and the search that finds the chat one of them names, likewise coroutine-answered: a
       membership call names one chat, and the title and the invitees of a creation ride in the request alone. */
    join_chat,             /* joinChat */
    leave_chat,            /* leaveChat */
    create_basic_group,    /* createNewBasicGroupChat */
    create_supergroup,     /* createNewSupergroupChat */
    search_public_chats,   /* searchPublicChats — the read that finds a public chat to join */
    get_chat_member,       /* getChatMember — the account's own status, before a moderation */
    set_chat_member_status /* setChatMemberStatus */
};

struct PendingRequest {
    RequestKind kind;
    core::TraceId trace_id;
    core::ChatId chat_id = 0;
    /* The awaiting query's slot when a coroutine asked (queries/pending_queries.hpp), 0 for a fire-and-forget request:
       the receive thread hands a slot's answer to that coroutine instead of applying it here. */
    std::uint64_t slot = 0;
    /* The media a send_photo or send_voice request hands TDLib, none for every other kind: what its delivery is
       published and counted with. It rides in the table because the answer comes back on the receive thread, where
       nothing else remembers what the command named. */
    MediaSend media{};

    [[nodiscard]] bool operator==(const PendingRequest&) const = default;
};

/* The four tables of a kind: what a request is called, whether a refusal can be fixed by a new prompt, what that
   prompt asks for, and the core code its rejection is reported under. Pure — no state, no logger. */

[[nodiscard]] constexpr std::string_view request_name(RequestKind r) noexcept {
    switch (r) {
    case RequestKind::authorization_state:
        return "getAuthorizationState";
    case RequestKind::parameters:
        return "setTdlibParameters";
    case RequestKind::qr_code:
        return "requestQrCodeAuthentication";
    case RequestKind::phone_number:
        return "setAuthenticationPhoneNumber";
    case RequestKind::code:
        return "checkAuthenticationCode";
    case RequestKind::password:
        return "checkAuthenticationPassword";
    case RequestKind::me:
        return "getMe";
    case RequestKind::contacts:
        return "getContacts";
    case RequestKind::send_message:
        return "sendMessage";
    case RequestKind::send_photo:
        return "sendPhoto";
    case RequestKind::send_voice:
        return "sendVoice";
    case RequestKind::typing:
        return "sendChatAction";
    case RequestKind::view_messages:
        return "viewMessages";
    case RequestKind::reaction:
        return "setMessageReactions";
    case RequestKind::proxy_add:
        return "addProxy";
    case RequestKind::proxy_disable:
        return "disableProxy";
    case RequestKind::close:
        return "close";
    case RequestKind::list_chats:
        return "getChats";
    case RequestKind::chat_info:
        return "getChat";
    case RequestKind::chat_history:
        return "getChatHistory";
    case RequestKind::search_messages:
        return "searchChatMessages";
    case RequestKind::search_chats:
        return "searchChats";
    case RequestKind::file_info:
        return "getFile";
    case RequestKind::download:
        return "downloadFile";
    case RequestKind::get_user:
        return "getUser";
    case RequestKind::get_contacts:
        return "getContacts";
    case RequestKind::add_contact:
        return "addContact";
    case RequestKind::delete_contacts:
        return "removeContacts";
    case RequestKind::import_contacts:
        return "importContacts";
    case RequestKind::block_sender:
    case RequestKind::unblock_sender:
        return "setMessageSenderBlockList";
    case RequestKind::set_username:
        return "setUsername";
    case RequestKind::set_bio:
        return "setBio";
    case RequestKind::set_profile_photo:
        return "setProfilePhoto";
    case RequestKind::pin_message:
        return "pinChatMessage";
    case RequestKind::delete_messages:
        return "deleteMessages";
    case RequestKind::edit_message_text:
        return "editMessageText";
    case RequestKind::forward_messages:
        return "forwardMessages";
    case RequestKind::management_send:
        return "sendMessage";
    case RequestKind::upload_media:
        return "preliminaryUploadFile";
    case RequestKind::download_file_info:
        return "getFile";
    case RequestKind::management_download:
        return "downloadFile";
    case RequestKind::join_chat:
        return "joinChat";
    case RequestKind::leave_chat:
        return "leaveChat";
    case RequestKind::create_basic_group:
        return "createNewBasicGroupChat";
    case RequestKind::create_supergroup:
        return "createNewSupergroupChat";
    case RequestKind::search_public_chats:
        return "searchPublicChats";
    case RequestKind::get_chat_member:
        return "getChatMember";
    case RequestKind::set_chat_member_status:
        return "setChatMemberStatus";
    }
    return "unknown";
}

/* The login requests: TDLib answers a refused credential with an error and stays in the state, which only a new
   prompt can fix; everything else needs the operator. */
[[nodiscard]] constexpr bool is_login_request(RequestKind r) noexcept {
    return r == RequestKind::parameters || r == RequestKind::qr_code || r == RequestKind::phone_number ||
           r == RequestKind::code || r == RequestKind::password;
}

/* What the operator types in for a login request; the QR code, the parameters and the phone number are not entered. */
[[nodiscard]] constexpr std::optional<AuthCredential> request_credential(RequestKind r) noexcept {
    switch (r) {
    case RequestKind::code:
        return AuthCredential::code;
    case RequestKind::password:
        return AuthCredential::password;
    default:
        return std::nullopt;
    }
}

/* The three requests that put a message into a chat — a text, a photo and a voice note. They draw on the chat's quota
   before the shared ceiling (RULE-RATE-03), a drop of any is counted as a dropped message, and the shutdown's first
   step waits for all to settle. */
[[nodiscard]] constexpr bool is_message_request(RequestKind r) noexcept {
    return r == RequestKind::send_message || r == RequestKind::send_photo || r == RequestKind::send_voice;
}

/* The core code a rejected request is reported under: a failed lookup of the session or the contacts is a
   connection problem, a refused outbound call a send failure (login requests go through handle_auth_error). A
   flood wait is named as such whatever the request was. */
[[nodiscard]] constexpr core::ErrorCode request_error_code(RequestKind r) noexcept {
    switch (r) {
    case RequestKind::authorization_state:
    case RequestKind::contacts:
        return core::ErrorCode::channel_connection_fail;
    case RequestKind::me:
    case RequestKind::send_message:
    case RequestKind::send_photo:
    case RequestKind::send_voice:
    case RequestKind::typing:
    case RequestKind::view_messages:
    case RequestKind::reaction:
        return core::ErrorCode::channel_send_fail;
    case RequestKind::proxy_add:
    case RequestKind::proxy_disable:
        return core::ErrorCode::config_invalid;
    case RequestKind::close:
        return core::ErrorCode::channel_connection_fail;
    case RequestKind::list_chats:
    case RequestKind::chat_info:
    case RequestKind::chat_history:
    case RequestKind::search_messages:
    case RequestKind::search_chats:
    case RequestKind::file_info:
    case RequestKind::download:
    case RequestKind::get_user:
    case RequestKind::get_contacts:
    case RequestKind::search_public_chats:
    case RequestKind::get_chat_member:
        return core::ErrorCode::channel_query_fail;
    /* A management write is a change of Telegram's state, so a refusal is the operation's own failure: the audit row
       records this code and the caller reads it. */
    case RequestKind::add_contact:
    case RequestKind::delete_contacts:
    case RequestKind::import_contacts:
    case RequestKind::block_sender:
    case RequestKind::unblock_sender:
    case RequestKind::set_username:
    case RequestKind::set_bio:
    case RequestKind::set_profile_photo:
    case RequestKind::pin_message:
    case RequestKind::delete_messages:
    case RequestKind::edit_message_text:
    case RequestKind::forward_messages:
    case RequestKind::management_send:
    case RequestKind::join_chat:
    case RequestKind::leave_chat:
    case RequestKind::create_basic_group:
    case RequestKind::create_supergroup:
    case RequestKind::set_chat_member_status:
        return core::ErrorCode::channel_send_fail;
    /* A transfer's refusal is neither a query's nor a send's: it has the transfer's own code, and the operation's row
       records it. */
    case RequestKind::upload_media:
    case RequestKind::download_file_info:
    case RequestKind::management_download:
        return core::ErrorCode::media_transfer_fail;
    case RequestKind::parameters:
    case RequestKind::qr_code:
    case RequestKind::phone_number:
    case RequestKind::code:
    case RequestKind::password:
        return core::ErrorCode::channel_auth_fail;
    }
    return core::ErrorCode::channel_send_fail;
}

/* Every request is registered here before it is sent and taken here before its answer is applied, so the receive
   thread never sees a response to a request it cannot look up. Bounded: past kMaxPendingRequests the oldest entry
   is forgotten and its id handed back, so a TDLib that stops answering cannot grow the table without end; that
   entry's answer is then logged as untracked. Thread-safe on its own: the receive thread (kickstart, getMe,
   getContacts), the prompt thread (code, password) and the bus pool (send, typing, viewMessages) all register,
   the receive thread takes. Never logs — the Warn for a forgotten entry is the caller's. */
class RequestTracker {
public:
    static constexpr std::size_t kMaxPendingRequests = 1024;

    /* forgotten_id is 0 when the table had room, else the id of the entry evicted to make room. */
    struct Registration {
        std::uint64_t id;
        std::uint64_t forgotten_id;
    };

    [[nodiscard]] Registration register_request(RequestKind kind, core::TraceId trace_id, core::ChatId chat_id,
                                                std::uint64_t slot = 0, MediaSend media = {});

    /* Forgets the entry, so a repeated or stale id is just any other untracked response. */
    [[nodiscard]] std::optional<PendingRequest> take(std::uint64_t req_id);

    /* The entries of one kind still in the table. */
    [[nodiscard]] std::size_t count(RequestKind kind) const;

private:
    /* mutable: count() locks it too, and a read must not race an eviction. */
    mutable std::mutex mutex_;
    /* In flight by query id, oldest first. */
    std::map<std::uint64_t, PendingRequest> requests_;
    std::uint64_t next_id_ = 1;
};

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_REQUEST_TRACKER_HPP
