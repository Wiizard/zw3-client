# Social API fields for the friends menu

These examples describe the additive ZWNET game API contract. They use fictional
players. During a rolling upgrade, older servers may omit the new fields.
Existing fields and response envelopes keep their current types.

| Endpoint | Field | Value |
| --- | --- | --- |
| `GET /social/friends` | `friends[].avatar_url` | Discord CDN URL or `null` |
| `GET /social/friends` | `friends[].last_seen_at` | UTC ISO 8601 timestamp ending in `Z`, or `null` |
| `GET /social/me` | `avatar_url` | Discord CDN URL or `null` |
| `GET /social/me` | `rank` | Object with integer `level` and `prestige`, or `null` |

## Friends

[Example friends list](friends.json) shows an offline player with a known last
activity and another player with no available history. The fields belong on the
friend object alongside `online`, `presence` and the existing optional `rank`.

Use `online` for current availability. The last confirmed in-game sign-in or
active heartbeat supplies `last_seen_at`. An offline event, presence expiry,
web login or friends list request cannot advance it. Hidden or unavailable
history returns `null`.

When `last_seen_at` is present, it takes precedence over all other times.
An explicit `null` clears the time in the list and the detail panel, including
during a reconnect. The client removes the old local entry and stops recording
observations for that friend. Only older responses that omit the field can use
legacy timestamps or the local cache.

## Own profile

The [profile example](me.json) describes the same player as the first friend
above. The game endpoint returns the fields directly on the existing profile.
The [unknown profile example](me-unknown.json) shows the fallback for both fields.

The rank uses the same level numbering as the friends list. Display level 1–54
and prestige 0–20 directly. Prestige zero is valid. An applicable current party
rank takes precedence over the most recent approved match rank. Leave an
unknown rank blank. Friends retain their existing rank metadata when present.

## Avatar handling

Both endpoints use `https://cdn.discordapp.com/avatars/{discord_user_id}/{avatar_hash}.png?size=128`.
A player with no saved avatar hash receives `null`. Use the default icon when
the URL is absent or the image is unavailable. Reuse an image while its URL is
unchanged. A new Discord sign-in can replace or remove an avatar.
