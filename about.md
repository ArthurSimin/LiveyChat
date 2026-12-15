# LiveyChat

Displays live YouTube, Twitch, or KICK chat messages in-game as a lightweight
overlay in the corner of your screen.

When a chatter's message contains a Geometry Dash level ID (a run of 6+ digits),
LiveyChat looks it up and replaces it with the clickable level name. IDs that
cannot be found stay as gray numbers. Clicking a resolved name opens that level
page directly in Geometry Dash.

## Setup

1. Enable the mod and choose a **Chat Platform** in the mod settings.
2. For YouTube, enter a live video ID and a free **YouTube Data API v3** key.
   For Twitch, enter a channel, token-owning login name, and a Twitch token with
   the `chat:read` scope. For KICK, enter the channel slug (e.g. `xqc`); no
   login or API key is needed for public chat.
3. The overlay connects to the selected stream and displays new messages.

For YouTube, optionally paste a raw `activeLiveChatId` into the **Live Chat ID**
field to skip the video -> chat resolution step.

The API key and Twitch token fields are masked in the settings menu, so the
stored credentials are not shown on screen.

## Notes

- Requires an internet connection. YouTube needs a YouTube Data API v3 key;
  Twitch needs a `chat:read` token.
- HTTP polling is rate-limited and asynchronous; it never blocks the game
  thread. Twitch/KICK use secure WebSocket chat connections.
- Messages are fetched with the official YouTube Data API v3 (`liveChat/messages`).
- KICK uses the same public Pusher WebSocket feed as its website because its
  official chat events require a public webhook server. The website feed is
  undocumented and may change.
