# LiveyChat

LiveyChat is a [Geode](https://geode-sdk.org/) mod for Geometry Dash that
displays live chat from **YouTube, Twitch, or KICK** directly inside the game.
When someone mentions a Geometry Dash level ID in chat, LiveyChat checks it
against the level service: valid IDs show the level name, while IDs that do not
resolve stay as gray numbers. Clicking a valid name opens its level page
in-game.

## Changelog (v2.0.2)

- Updated the mod to stable **Geode 6.1.0** (leaving the v6 alpha line).
- The **YouTube Data API Key** is now masked in the settings menu: the field
  shows dots instead of the stored key.
- The **Twitch OAuth Token** uses the same masked field.

## Changelog (v2.0.1)

- Clicking a chat level while playing now leaves the level first and opens the
  level page from the menu. Previously the page was pushed on top of the
  running level, which could crash the game when leaving the level.
- Clicking a chat level in the level editor now opens it after you leave the
  editor, instead of pushing a page over the editor.
- Level pages are never opened during loading screens or scene transitions.
- Repeated clicks on the same level no longer open duplicate level pages.

## Changelog (v2.0.0)

- Migrated mod compatibility to Geode v6 and Geometry Dash 2.2091.
- Added Twitch IRC live chat over a secure WebSocket.
- Added KICK live chat through its public channel chat feed.
- Added a provider selector and platform-specific connection status.
- Kept YouTube live chat and clickable Geometry Dash level IDs.

---

## Features

- **Live chat overlay** shown in the corner of the screen (top-right by
  default, position is configurable).
- **Three chat providers** - choose YouTube, Twitch, or KICK in the mod
  settings.
- **Automatic level-ID detection** inside chat messages. This handles plain
  numbers (`148812853`) as well as comma-separated numbers that people use to
  get around chat filters (`146,175,134` or `1,4,6,1,7,5,1,3,4`). The commas
  are stripped and the number becomes clickable.
- **Click-to-open** - clicking a valid level name opens that level's page in
  Geometry Dash. While playing or editing, LiveyChat gets back to a menu
  safely first instead of breaking the game.
- **Level-ID validation** - confirmed missing IDs stay gray. Network failures
  get one retry and are not cached as invalid, so a later mention can retry.
- **Fully asynchronous** - chat fetching runs off the game thread, so nothing
  freezes. Requests are rate-limited with a configurable poll interval.
- **Configurable overlay** - toggle it on/off, change its position, adjust the
  background opacity, cap the number of visible messages, hide the title or the
  status line.
- **Animated scrolling** - when the message limit is reached, the top row
  slides up and fades while the other rows move into place.
- **Clear status and error messages** - the overlay tells you when it is
  connected, waiting, or what exactly is wrong (missing key, not a live stream,
  live chat disabled, etc.).

---

  ## Preview
<img width="1600" height="900" alt="image" src="https://github.com/user-attachments/assets/f100fba5-862b-42e9-aff6-a6a03045e12c" />



---

## Requirements

- Geometry Dash **2.2091** or later.
- [Geode](https://geode-sdk.org/install) **6.1.0** or later installed and working.
- An internet connection.
- Setup credentials depend on the provider: YouTube API key, Twitch chat token,
  or KICK channel slug.

---

## Installation

### Option A - use a prebuilt release

1. Download `liveychat.youtube-chat.geode` from the
   [Releases](https://github.com/ArthurSimin/LiveyChat/releases) page.
2. Place the file inside Geometry Dash's Geode mods folder:

   - Windows (Steam):
     `C:\Program Files (x86)\Steam\steamapps\common\Geometry Dash\geode\mods\`

   You can also open that folder from inside the game (Geode menu, then the
   "Open Mods Folder" button).
3. Launch Geometry Dash. LiveyChat appears in the Geode mods list.

### Option B - build it yourself

```bash
# Requires the Geode CLI and SDK (https://docs.geode-sdk.org/getting-started/)
geode build
```

This compiles the mod and installs it into your game automatically.

---

## Setting up chat providers

Select **Chat Platform** in the LiveyChat settings, then fill in that provider's
fields. Messages from the selected stream appear in the same overlay.

### Twitch

Twitch requires a Twitch **User Access Token** with the `chat:read` scope and
the login name of the Twitch account associated with that token. This account
does not need to be the broadcaster, and LiveyChat only reads chat (it never
sends messages).

1. Create a Twitch access token that grants `chat:read`. Use a trusted OAuth
   token tool or your own Twitch developer application; do not share the token.
2. In LiveyChat settings, set **Chat Platform** to `twitch`.
3. Enter the channel login (the name in `twitch.tv/<name>`), your token-owning
   **Twitch Login Name**, and the token in **Twitch OAuth Token**. The token may
   be entered with or without the `oauth:` prefix.

Twitch IRC authentication is required by Twitch. Treat the token like a
password: anyone who obtains it can use its granted scopes. Revoke it from your
Twitch account's connected-apps page if it is exposed.

### KICK

1. In LiveyChat settings, set **Chat Platform** to `kick`.
2. Enter the channel slug from the channel URL in **KICK Channel**. For example,
   for `https://kick.com/xqc`, enter `xqc`.
3. No KICK login or API key is needed for reading public chat.

KICK's documented public API delivers chat through webhooks, which require a
publicly reachable callback server and are not suitable for a standalone game
mod. LiveyChat therefore reads the same public Pusher WebSocket chat feed used
by KICK's website. This is an undocumented website transport and could change
if KICK updates its service. Channel lookup may also be blocked by KICK's
anti-bot protection on some networks.

### YouTube

YouTube continues to use the official YouTube Data API v3 and needs a free API
key. Select `youtube` in **Chat Platform**, enter a live video ID or a raw live
chat ID, and add your API key.

#### Getting a YouTube Data API key

LiveyChat reads chat through the official YouTube Data API v3, which requires a
free API key.

1. Go to <https://console.cloud.google.com/> and sign in.
2. Create a new project (or select an existing one).
3. Open **APIs & Services -> Library**, search for **YouTube Data API v3**,
   and click **Enable**.
4. Open **APIs & Services -> Credentials -> Create credentials -> API key**.
5. Copy the key. Optionally edit it and restrict it to **YouTube Data API v3**
   only (leave "Application restrictions" set to none, since the request comes
   from your own machine).

For this kind of public-data request, choose the **API key / public
credentials** option, not the OAuth "user credentials" option.

---

## Configuration

Open Geometry Dash, go to the Geode menu, find **LiveyChat**, and open its
settings. Choose one chat platform at a time. The available settings are:

| Setting | Type | Default | Description |
|---|---|---|---|
| `Enabled` | bool | on | Show the chat overlay and start fetching. |
| `Chat Platform` | choice | youtube | Provider to display: `youtube`, `twitch`, or `kick`. |
| `YouTube Video ID` | string | empty | The 11-character ID of a **live** stream (from the video URL). |
| `Live Chat ID (optional)` | string | empty | A raw `activeLiveChatId`. Overrides the video ID when set. |
| `YouTube Data API Key` | string | empty | Your YouTube Data API v3 key. |
| `Twitch Channel` | string | empty | Twitch channel login name, e.g. `twitchdev`. |
| `Twitch Login Name` | string | empty | Login name of the account used to obtain the Twitch token. |
| `Twitch OAuth Token` | string | empty | Twitch User Access Token with `chat:read`; keep it private. |
| `KICK Channel` | string | empty | KICK channel slug, e.g. `xqc`. |
| `Overlay Position` | choice | top-right | Where the overlay anchors (`top-right`, `top-left`, `bottom-right`, `bottom-left`). |
| `Background Opacity` | float | 0.55 | Opacity of the overlay background (0 to 1). |
| `Max Messages` | int | 7 | How many recent messages are kept on screen (1 to 20). |
| `Poll Interval (seconds)` | float | 5 | How often to fetch new messages (1 to 60). |
| `Show Title` | bool | on | Show the "LIVE CHAT" header. |
| `Show Status` | bool | on | Show the connection/error status line. |

---

## How to use it

1. Select the desired **Chat Platform** and enter the provider settings above.
2. Turn on **Enabled**.
3. The overlay appears and its status line reports the connection state.
4. New messages scroll in. A detected ID starts as a gray number; if it
   resolves, it changes to the green level name. Missing IDs stay gray numbers.
5. Click a resolved level name to open its page. While you are playing a
   level it leaves the level first, and in the editor it opens the page after
   you leave the editor, so the game never breaks.

---

## Troubleshooting

The overlay's status line reports what is happening:

| Status | Meaning / fix |
|---|---|
| `Not connected` | Overlay started but nothing fetched yet. |
| `Not configured: set a Video ID (or Live Chat ID).` | Select YouTube and fill in the video ID (or chat ID). |
| `YouTube Data API key required` | Add a YouTube API key in settings. |
| `Twitch setup required...` | Fill in channel, token-owning login, and a Twitch `chat:read` token. |
| `Not configured: set a KICK Channel slug.` | Enter the channel slug from `kick.com/<slug>`. |
| `KICK channel lookup failed...` | Check the slug/network; KICK anti-bot protection can block lookups. |
| `No live stream found...` | The video is not live, not public, or the ID is wrong. |
| `That video is not a live stream.` | The video is a normal/uploaded video. |
| `Live chat is not active...` | The stream is live but its chat is disabled. |
| `YouTube API error: ...` | Usually an invalid/disabled API key. |

---

## Building from source

Prerequisites:

- Geode v6 CLI and SDK (see the
  [Geode getting-started guide](https://docs.geode-sdk.org/getting-started/)).
- A C++23 toolchain. On Linux, building a Windows mod also requires the
  MinGW-w64 cross-compiler and Windows SDK binaries
  (`geode sdk install-linux`).

```bash
git clone https://github.com/ArthurSimin/LiveyChat.git
cd LiveyChat
geode build
```

The packaged mod is written to `build/liveychat.youtube-chat.geode` and is
installed automatically if a Geode profile is configured.

---

## How it works

- **YouTube** uses the YouTube Data API v3: it resolves the video ID to an
  `activeLiveChatId`, then polls `liveChat/messages` with page tokens.
- **Twitch** reads IRC messages from Twitch's secure WebSocket endpoint and
  authenticates using the configured `chat:read` token.
- **KICK** looks up the channel's chatroom ID, then subscribes to its public
  Pusher WebSocket chatroom feed (the same website transport as KICK chat).
- **Networking** uses Geode async tasks for HTTP requests and a background
  worker for Twitch/KICK WebSocket traffic. Results are handed back to the
  game thread for status updates and chat rendering.
- **Rendering** uses a cocos2d `CCLayer` added to Geode's `OverlayManager`, so
  it persists across every scene. Messages are laid out as word-wrapped text,
  detected IDs are individual `CCMenuItemSpriteExtra` nodes, and the oldest
  visible message slides up and fades when a new message pushes it off screen.
- **Level detection** uses a regex, strips commas, and validates the result is
  a 6+ digit number that fits in an int. Each ID is checked with the game's
  level lookup. Results are matched to the requested ID, and network failures
  remain retryable. Clicking an ID fetches the level's metadata first, then
  opens its page.

---

## Notes / limitations

- The free YouTube Data API quota is 10,000 units/day, and each
  `liveChat/messages` call costs 5 units. At the default 5-second interval a
  long stream can exhaust the daily quota in a few hours; increase the poll
  interval for long sessions.
- There is no reliable way to tell a comma-separated level ID apart from a
  large comma-separated number (for example "1,000,000"), so any 6+ digit
  number, with or without commas, is treated as a level ID.
- Twitch access tokens are stored in Geode's mod settings. Only use a token
  with the minimum required `chat:read` scope, and revoke it if exposed.
- KICK chat uses an undocumented public WebSocket transport; KICK can change or
  restrict it without notice. KICK's official webhook API requires a backend
  callback and is not used here.

---

## License

Licensed under the MIT License. See [LICENSE](LICENSE).
