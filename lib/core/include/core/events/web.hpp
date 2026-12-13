/** @file web.hpp WebContentEvent — one document the web source made of an allowlisted address, for the store */

#ifndef CORE_EVENTS_WEB_HPP
#define CORE_EVENTS_WEB_HPP

#include "core/events/envelope.hpp"
#include "core/types.hpp"
#include "core/web/iweb_content_source.hpp"

namespace aw::smlq_sfw::core::events {

/* An event, not a command: a fetch of a configured feed or of an explicit public page produced a document, and
   every consumer may take it. The store is the one that does — it keeps the document under a hash of its canonical
   address, so a second fetch inside the dedup window adds nothing — but the publisher names no consumer. The
   document's text is data a page authored: it reaches a prompt as a quoted document with its source, never as an
   instruction, and this event is where that journey starts. */
struct WebContentEvent {
    TraceId trace_id;
    web::ContentDocument document;
};
static_assert(events::HasTraceFirst<WebContentEvent>);

} // namespace aw::smlq_sfw::core::events

#endif // CORE_EVENTS_WEB_HPP
