# MVP Groups

## Goal

The bot works with groups and channels: on an owner command she joins, leaves, creates and moderates, and she answers in a group only when a setting says so.

## Scope

- Membership: join, leave, create a basic group or supergroup.
- Member status: ban, mute, restrict.
- Public discovery through search.
- Group answering behind an off-by-default setting.

## Modules

### Membership

- `joinChat`, `leaveChat`, `createNewBasicGroupChat`, `createNewSupergroupChat`, wrapped by `IChannelManagement` and executed only by `channel_tg`.
- Join and leave are reversible and need an owner command; a new group needs the owner confirmation of [the owner command](../docs/EVENT_FLOW.md#the-owner-command).
- Public discovery uses `searchPublicChats`; the results are bounded DTOs, never TDLib objects.

### Member status

- `setChatMemberStatus` with restrict or administrator status objects for mute and ban; the moderator path is confirmation-gated like every destructive operation.
- The bot refuses to moderate the husband and refuses to act on a chat it is not an administrator of, with the rule named.

### Answering in groups

- `RULE-CHAT-12`: groups and channels are answered only behind an explicit `telegram.*` setting that is off by default — a reply in a group is a broadcast and never an accident.
- Management operations on groups are owner commands regardless of that setting.

## Observability

- Add `group_ops_total{op,status}`, `group_membership_changes_total` and `permission_denied_total`.
- Add `TELEGRAM_RATE_LIMIT`, `PERMISSION_DENIED` and `INVALID_OPERATION`.
- Audit actor, chat, member, operation, confirmation id and trace id.

## Technical Decisions

1. Answering and managing are separate permissions: a setting that allows replies does not allow moderation, and an owner command that manages does not open the chat to replies.
2. The bot never moderates the husband and never acts where it is not an administrator.
3. Join/leave are reversible and confirmation-free; creation, ban and mute are destructive and confirmation-gated.
4. Flood waits use the server's own delay, as in every other management operation.

## Target Modules & Interfaces

- **Management**: `IChannelManagement` group operations, `SetChatMemberStatusCommand`.
- **Channel**: `channel_tg/src/management/` group operations, public search.
- **Config**: the `telegram.*` group-answering setting (off by default).
- **Metrics/tests**: join/leave round trip, ban and mute with confirmation, husband protection, non-admin refusal, group-answering default.

## Success Criteria

- [ ] The bot joins and leaves groups and channels when enabled.
- [ ] The bot creates and moderates within the confirmation and permission rules.
- [ ] Groups are answered only behind the explicit setting.
- [ ] The bot never moderates the husband or a chat it does not administer.
