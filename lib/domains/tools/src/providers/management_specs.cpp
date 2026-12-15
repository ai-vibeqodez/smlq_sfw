/** @file management_specs.cpp The twenty management tool schemas: one catalog entry per write operation */

#include "providers/management_specs.hpp"

#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::tools {

namespace {

struct ToolText {
    std::string_view name;
    std::string_view description;
    std::string_view parameters;
    std::string_view search_text;
};

/* The confirmation first — the thirteen whose rule needs the owner's explicit second step. */
constexpr std::array<ToolText, 20> kTools{{
    {"add_contact", "Добавить или изменить контакт Telegram по номеру телефона.",
     R"({"type":"object","properties":{"user_id":{"type":"integer","description":"Кому записать контакт."},"phone_number":{"type":"string","description":"Номер телефона."},"first_name":{"type":"string","description":"Имя."},"last_name":{"type":"string","description":"Фамилия, можно не указывать."}},"required":["user_id","phone_number","first_name"]})",
     "контакт, добавить, телефон"},
    {"delete_contacts", "Удалить контакт из списка. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"user_id":{"type":"integer","description":"Кого удалить из контактов."}},"required":["user_id"]})",
     "контакт, удалить, запись"},
    {"import_contacts", "Импортировать несколько контактов сразу. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"contacts":{"type":"array","description":"Контакты: телефон, имя и фамилия.","items":{"type":"object","properties":{"phone_number":{"type":"string","description":"Номер телефона."},"first_name":{"type":"string","description":"Имя."},"last_name":{"type":"string","description":"Фамилия, можно не указывать."}},"required":["phone_number","first_name"]}}},"required":["contacts"]})",
     "контакты, импорт, список"},
    {"block", "Заблокировать пользователя в Telegram. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"user_id":{"type":"integer","description":"Кого заблокировать."}},"required":["user_id"]})",
     "блокировка, пользователь, запрет"},
    {"unblock", "Разблокировать пользователя в Telegram. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"user_id":{"type":"integer","description":"Кого разблокировать."}},"required":["user_id"]})",
     "разблокировать, пользователь, блок"},
    {"set_username", "Изменить имя пользователя аккаунта. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"username":{"type":"string","description":"Новое имя пользователя."}},"required":["username"]})",
     "профиль, имя, username"},
    {"set_bio", "Изменить описание аккаунта. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"bio":{"type":"string","description":"Новое описание; пустая строка его очищает."}},"required":["bio"]})",
     "профиль, описание, био"},
    {"set_profile_photo", "Установить фотографию профиля из локального файла. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"path":{"type":"string","description":"Путь к файлу изображения."}},"required":["path"]})",
     "профиль, фотография, аватар"},
    {"delete_messages", "Удалить сообщения текущего чата. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"chat_id":{"type":"integer","description":"Чат, из которого удалять; только этот чат."},"message_ids":{"type":"array","items":{"type":"integer"},"description":"Какие сообщения удалить."}},"required":["chat_id","message_ids"]})",
     "сообщения, удалить, чат"},
    {"edit_message_text", "Изменить текст сообщения текущего чата. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"chat_id":{"type":"integer","description":"Чат сообщения; только этот чат."},"message_id":{"type":"integer","description":"Какое сообщение изменить."},"text":{"type":"string","description":"Новый текст."}},"required":["chat_id","message_id","text"]})",
     "сообщение, изменить, текст"},
    {"forward_messages", "Переслать сообщения текущего чата в другой чат. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"chat_id":{"type":"integer","description":"Чат-получатель."},"message_ids":{"type":"array","items":{"type":"integer"},"description":"Какие сообщения переслать."}},"required":["chat_id","message_ids"]})",
     "переслать, сообщения, чат"},
    {"create_basic_group_chat", "Создать обычную группу. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"title":{"type":"string","description":"Название группы."},"user_ids":{"type":"array","items":{"type":"integer"},"description":"Кого сразу добавить."}},"required":["title"]})",
     "группа, создать, чат"},
    {"create_supergroup_chat", "Создать супергруппу или канал. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"title":{"type":"string","description":"Название."},"is_channel":{"type":"boolean","description":"Сделать каналом."}},"required":["title"]})",
     "канал, супергруппа, создать"},
    {"set_chat_member_status", "Заглушить или забанить участника чата. Требует подтверждения владельца.",
     R"({"type":"object","properties":{"chat_id":{"type":"integer","description":"Чат, где действует участник."},"user_id":{"type":"integer","description":"Кого ограничить."},"moderation":{"type":"string","enum":["mute","ban"],"description":"Заглушить или забанить."}},"required":["chat_id","user_id","moderation"]})",
     "участник, мут, бан"},
    {"pin_message", "Закрепить сообщение текущего чата.",
     R"({"type":"object","properties":{"chat_id":{"type":"integer","description":"Чат сообщения; только этот чат."},"message_id":{"type":"integer","description":"Какое сообщение закрепить."}},"required":["chat_id","message_id"]})",
     "закрепить, сообщение, чат"},
    {"send_message", "Отправить сообщение в текущий чат.",
     R"({"type":"object","properties":{"chat_id":{"type":"integer","description":"Чат, куда писать; только этот чат."},"text":{"type":"string","description":"Текст сообщения."},"reply_to_message_id":{"type":"integer","description":"Ответить на это сообщение, если нужно."}},"required":["chat_id","text"]})",
     "отправить, сообщение, написать"},
    {"upload_media", "Загрузить локальный файл в Telegram.",
     R"({"type":"object","properties":{"path":{"type":"string","description":"Путь к локальному файлу."},"kind":{"type":"string","enum":["photo","voice","video","document","sticker","video_note"],"description":"Что это за файл."}},"required":["path"]})",
     "файл, загрузить, медиа"},
    {"download_media", "Скачать файл, который хранит Telegram.",
     R"({"type":"object","properties":{"file_id":{"type":"integer","description":"Идентификатор файла Telegram."},"kind":{"type":"string","enum":["photo","voice","video","document","sticker","video_note"],"description":"Что это за файл."}},"required":["file_id"]})",
     "файл, скачать, медиа"},
    {"join_chat", "Вступить в чат или группу.",
     R"({"type":"object","properties":{"chat_id":{"type":"integer","description":"В какой чат вступить."}},"required":["chat_id"]})",
     "вступить, чат, группа"},
    {"leave_chat", "Выйти из чата или группы.",
     R"({"type":"object","properties":{"chat_id":{"type":"integer","description":"Из какого чата выйти."}},"required":["chat_id"]})",
     "выйти, покинуть, чат"},
}};

} // namespace

std::vector<core::ToolSpec> management_tool_specs() {
    std::vector<core::ToolSpec> specs;
    specs.reserve(kTools.size());
    for (const auto& tool : kTools) {
        specs.push_back(core::ToolSpec{std::string{tool.name}, std::string{tool.description},
                                       std::string{tool.parameters}, std::string{tool.search_text}});
    }
    return specs;
}

} // namespace aw::smlq_sfw::tools
