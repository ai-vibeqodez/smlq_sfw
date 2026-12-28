# Debt

A `ponytail:` marker is a deliberate shortcut with a known ceiling — not a TODO and not a bug: the code works today
and the better version is written down instead of half-built. `scripts/gen_debt.py` generates the table below from
every marker under `app/` and `lib/`, and `make debt-check` fails the gate when the two disagree. Paying a debt means
deleting the marker and regenerating this page in the same commit, so the row goes with it.

42 markers

| Marker | File:line | Ceiling | Upgrade path |
|---|---|---|---|
| `web_ingest.cpp` | `app/src/wiring/web_ingest.cpp:67` | a fetch in flight outlives the cancellation | a CancellationToken on IWebContentSource::fetch. |
| `illm_client.hpp` | `lib/core/include/core/llm/illm_client.hpp:97` | raw message text, no `search_document:`/`search_query:` prefix | a per-model prefix pair if recall quality binds. |
| `config.cpp` | `lib/core/src/config/config.cpp:193` | the DOM and the file text keep unwiped secret copies | read the file in app or grant the edge |
| `handler.hpp` | `lib/domains/brain/include/brain/handler.hpp:275` | a throw inside co_spawn strands its group count | make add transactional in aw::tpl. |
| `turn_pipeline.hpp` | `lib/domains/brain/include/brain/turn_pipeline.hpp:336` | an absent nonce source frames with no nonce | a required parameter, a fixed source in every rig |
| `attitude_engine.cpp` | `lib/domains/brain/src/character/attitude_engine.cpp:53` | the load and the write are two store calls, so two updates of one chat at the same instant lose one | Brain's one lane serialises a chat's turns; an update-and-return in the store when a second writer appears. |
| `mood_engine.cpp` | `lib/domains/brain/src/character/mood_engine.cpp:61` | the load and the write are two store calls, so two updates of one chat at the same instant lose one | Brain's one lane serialises a chat's turns; an update-and-return in the store when a second writer appears. |
| `token_budget.hpp` | `lib/domains/brain/src/prompt/token_budget.hpp:15` | a byte estimate, not a tokenizer | a SentencePiece model if the budget ever binds. |
| `turn_pipeline.cpp` | `lib/domains/brain/src/turn/turn_pipeline.cpp:223` | a deferred image reads as typed text to the morning turn and both tails | a kind on the queue's row |
| `turn_pipeline.cpp` | `lib/domains/brain/src/turn/turn_pipeline.cpp:323` | fallback vectors stay invisible until re-embedded | a backfill if rotation repeats. |
| `turn_pipeline_reply.cpp` | `lib/domains/brain/src/turn/turn_pipeline_reply.cpp:33` | the delivery loop polls the chunker every 10 ms | a wake-up from the stream's thread if that ever shows |
| `tg_channel.cpp` | `lib/domains/channel_tg/src/channel/tg_channel.cpp:76` | the system wall clock | a seam only if a test must move a confirmation past its expiry here. |
| `tg_channel_auth.cpp` | `lib/domains/channel_tg/src/channel/tg_channel_auth.cpp:264` | TDLib and the tty keep their own copies | mlock/PR_SET_DUMPABLE if a core dump enters scope. |
| `tg_channel_factory.hpp` | `lib/domains/channel_tg/src/channel/tg_channel_factory.hpp:42` | 3 s is a fixed value | a telegram.* setting only if an operator must tune the stop timeout. |
| `tg_channel_impl.hpp` | `lib/domains/channel_tg/src/channel/tg_channel_impl.hpp:103` | no send is queued, so a third part in the burst window is lost | queue it if a feature needs more. |
| `tg_channel_media.cpp` | `lib/domains/channel_tg/src/channel/tg_channel_media.cpp:82` | one thumbnail stands for a moving image | frame extraction through a media dependency |
| `tg_channel_photo.cpp` | `lib/domains/channel_tg/src/channel/tg_channel_photo.cpp:31` | any file a command names is sent | confine the path to image.output_dir when a second producer appears. |
| `outbound_limiter.hpp` | `lib/domains/channel_tg/src/limits/outbound_limiter.hpp:74` | a fixed budget per method | a telegram.* setting only if an operator must tune it. |
| `outbound_voice.cpp` | `lib/domains/channel_tg/src/outbound/outbound_voice.cpp:34` | a run killed mid-upload leaves its note in the outbox | sweep the directory at open if crashes ever accumulate them |
| `pending_downloads.hpp` | `lib/domains/channel_tg/src/queries/pending_downloads.hpp:27` | 30 s is a fixed value | a media.* setting only if an operator must tune it. |
| `pending_queries.hpp` | `lib/domains/channel_tg/src/queries/pending_queries.hpp:32` | 5 s is a fixed value | a telegram.* setting only if an operator must tune it. |
| `tool_executor.cpp` | `lib/domains/tools/src/executor/tool_executor.cpp:198` | a hung provider outlives its call | a timer-only token cancelling the loser is the thorough form. |
| `job_gate.hpp` | `lib/infra/comfy/src/job_gate.hpp:26` | a waiter polls the gate every 250 ms | a condition-variable awaiter in tpl would wake it at once. |
| `opus_encoder.cpp` | `lib/infra/speech/src/opus_encoder.cpp:101` | linear resampling sets the pace and shifts the pitch with it | libspeexdsp, when a pace is asked for |
| `speech_transcriber.cpp` | `lib/infra/speech/src/speech_transcriber.cpp:63` | the multipart body copies the note | upgrade path: a curl_mime file part that streams the bytes. |
| `history_importer.hpp` | `lib/infra/storage/include/storage/history_importer.hpp:45` | one serial embedding call per message | a batched request if a long import binds on latency. |
| `history_importer.cpp` | `lib/infra/storage/src/history_importer.cpp:70` | the export is held and parsed whole in RAM | a streaming reader if a multi-gigabyte export binds. |
| `sqlite_audit_store.cpp` | `lib/infra/storage/src/sqlite_audit_store.cpp:6` | a busy wait blocks a pool thread | a storage thread if it ever starves the pool. |
| `sqlite_deferred_turn_store.cpp` | `lib/infra/storage/src/sqlite_deferred_turn_store.cpp:6` | a busy wait blocks a pool thread | a storage thread if it ever starves the pool. |
| `sqlite_memory_store.cpp` | `lib/infra/storage/src/sqlite_memory_store.cpp:6` | a busy wait blocks a pool thread | a storage thread if it ever starves the pool. |
| `sqlite_memory_store.cpp` | `lib/infra/storage/src/sqlite_memory_store.cpp:304` | application-side cosine over the newest 32 rows | a vector extension or pgvector if the window binds. |
| `sqlite_note_store.cpp` | `lib/infra/storage/src/sqlite_note_store.cpp:154` | a LIKE scan, ASCII case-insensitive only | an FTS5 index if the scan or Russian case binds. |
| `sqlite_web_store.cpp` | `lib/infra/storage/src/sqlite_web_store.cpp:204` | a 2,000-chunk cosine scan in the application per turn | a vector extension when the scan binds |
| `web_content_source.cpp` | `lib/infra/web/src/web_content_source.cpp:46` | a document-relative redirect is refused, not merged | RFC 3986's merge, if a public site ever needs it |
| `tcp_stream.hpp` | `lib/shared/platform/include/platform/tcp_stream.hpp:39` | a write waits for a peer that stops reading | a slice-bounded write its caller retries |
| `child_process.cpp` | `lib/shared/platform/src/win32/child_process.cpp:13` | no stdio server starts on Windows | CreateProcessW with pipes once a console is exercised. |
| `console_line.cpp` | `lib/shared/platform/src/win32/console_line.cpp:14` | never exercised on a real Windows console, so input never arrives | implement with ReadConsoleW. |
| `file_mode.cpp` | `lib/shared/platform/src/win32/file_mode.cpp:12` | no per-file protection | a protected per-file DACL, as private_dir.cpp sets on a directory |
| `file_watch.cpp` | `lib/shared/platform/src/win32/file_watch.cpp:26` | polling sees a change up to one slice late and misses a rewrite that leaves the size and the write time unchanged | ReadDirectoryChangesW with an overlapped read is the event-exact form. |
| `process.cpp` | `lib/shared/platform/src/win32/process.cpp:88` | no timeout, so a hung child blocks the caller | add one if run_command ever launches a daemon. |
| `terminal_echo.cpp` | `lib/shared/platform/src/win32/terminal_echo.cpp:14` | no echo-off, so a Windows login echoes the password | SetConsoleMode once a console is exercised. |
| `qr_code.cpp` | `lib/shared/qr/src/qr_code.cpp:158` | the standard's remainder bits are left light | write them if the check counts every module. |
