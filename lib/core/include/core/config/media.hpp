/** @file media.hpp MediaConfig — the transcriber's address and the caps hearing applies to a voice note, and the
    switches, the cap and the description's bound seeing applies to an image */

#ifndef CORE_CONFIG_MEDIA_HPP
#define CORE_CONFIG_MEDIA_HPP

#include <cstdint>
#include <string>

namespace aw::smlq_sfw::core {

/* The transcription server, as the speech phase's client reads it: the base URL its paths are appended to, and the model
   the multipart request names. Empty `endpoint` is the documented "feature off" — a voice note is then dropped with a
   named reason instead of answered from nothing — so the field is text and not an Endpoint, which has no empty value. A
   non-empty one must still be the same base URL shape, and is checked by that type's rule; an endpoint with no model is
   refused, because a request that names no model is one the service cannot answer. */
struct MediaTranscriptionConfig {
    std::string endpoint;
    /* e.g. "Systran/faster-whisper-small": whatever the service was started with, echoed as the `model` part. */
    std::string model;
};

/* What hearing reads besides the settings its own tasks add: the cap on a spoken file, and the cap on the note. Twenty
   MiB is orders of magnitude above a five-minute Opus note (a few hundred kilobytes) and is first of all the bound on
   what this process will hold in memory for one download; a note longer than five minutes is not a message to answer,
   and both caps are checked before anything is downloaded (RULE-CHAT-13). */
struct MediaConfig {
    MediaTranscriptionConfig transcription;
    std::uint64_t max_file_bytes = std::uint64_t{20} * 1024U * 1024U;
    std::int32_t voice_max_seconds = 300;
    /* Seeing has no server of its own — the reply model describes the image — so its off switch is this flag, and on
       is the default. `analyse_contacts` lifts the rule that a contact's image is not read: describing every
       contact's picture is a cost with no user until the operator asks for it (RULE-CHAT-14). */
    bool vision_enabled = true;
    bool analyse_contacts = false;
    /* The cap on one image, checked on the message's own number before any download. The largest photo Telegram
       sends is a few MiB; this is first of all the bound on what the process holds for one download. */
    std::uint64_t max_image_bytes = std::uint64_t{20} * 1024U * 1024U;
    /* How much of the model's description of an image reaches the prompt: cut at the adapter, at a code-point
       boundary, because a prompt is a budget and the description is the one part of it the model writes. */
    std::uint32_t description_max_chars = 2000;
    /* The model the describer asks the reply server for, sent as `model`. Empty means the primary chat provider's model — the reply server
       loads one model and its projector, so a second name would be a config that names a model the server has not. */
    std::string vision_model;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CONFIG_MEDIA_HPP
