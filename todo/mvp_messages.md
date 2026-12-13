# MVP Messages

## Goal

The bot manages messages and files: it pins, deletes, edits, forwards and replies on an owner command, and it uploads and downloads files — every destructive operation confirmed and auditable.

## Scope

- Message operations: pin, delete, edit, forward, reply.
- File transfer: upload and download.
- The same confirmation, idempotency and audit path as contacts.

## Modules

### Message operations

- `pinChatMessage`, `deleteMessages`, `editMessageText`, `forwardMessages` and `sendMessage` with reply-to metadata, wrapped by `IChannelManagement` and executed only by `channel_tg`.
- Destructive operations (delete, edit over someone else's message where Telegram allows, forward with an unexpected target) require the owner confirmation of [the owner command](../docs/EVENT_FLOW.md#the-owner-command) with its nonce and audit row.
- Every operation carries the target chat and message ids, validated against the triggering chat's scope.

### File transfer

- `uploadFile` and `getFile` for bounded files; the bytes travel through the channel, never through Brain.
- A file operation is typed (`UploadMediaCommand` / a download response) with size and type caps; a download that exceeds the cap is refused before it starts.
- Photos and voice use the same transfer from their own phases; this phase adds the generic command and the caps.

## Observability

- Add `message_ops_total{op,status}`, `media_transfer_bytes{direction}` and `confirmation_expiry_total`.
- Add `MEDIA_TRANSFER_FAIL`, `CONFIRMATION_REQUIRED` and `CONFIRMATION_EXPIRED`.
- Audit actor, operation, target, confirmation id, result and trace id; redact message text.

## Technical Decisions

1. Destructive operations are separately typed commands, so the confirmation cannot be forgotten by a caller.
2. Idempotency keys cover every operation: a retried forward cannot double-send.
3. File transfer is bounded at the channel; a large file is refused with a code rather than streamed into memory.
4. Message edits from this phase are management operations; the bot's own replies are never edited after they are sent — a live reply arrives as consecutive messages (`RULE-CONTENT-09`) — so no edit command of her own exists to bucket.

## Target Modules & Interfaces

- **Management**: `DeleteMessagesCommand`, `SetChatMemberStatusCommand` (shared with groups), `UploadMediaCommand`, `ManagementResponse`.
- **Channel**: the message operations and the file transfer.
- **Tables**: the audit and confirmation tables of Contacts, in `state.sqlite3` through `core::IAuditStore`.
- **Metrics/tests**: scope validation, confirmation expiry, idempotency, transfer caps, failure report.

## Success Criteria

- [ ] The bot pins, deletes, edits, forwards and replies with the required confirmation.
- [ ] A destructive retry cannot repeat the operation.
- [ ] The bot uploads and downloads files inside the caps.
- [ ] Every operation is auditable and permission-checked.
