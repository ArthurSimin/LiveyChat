#include <Geode/Geode.hpp>

#include <Geode/loader/SettingV3.hpp>
#include <Geode/loader/GameEvent.hpp>
#include <Geode/ui/OverlayManager.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <arc/time/Sleep.hpp>
#include <curl/curl.h>
#include <curl/websockets.h>

#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/LevelInfoLayer.hpp>
#include <Geode/binding/CCMenuItemSpriteExtra.hpp>
#include <Geode/binding/GJSearchObject.hpp>
#include <Geode/binding/GameLevelManager.hpp>
#include <Geode/binding/LevelManagerDelegate.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <regex>
#include <memory>
#include <cctype>
#include <condition_variable>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace geode::prelude;

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------

// Overlay geometry ("points"). Width shrinks to fit content; height is dynamic.
constexpr float kMaxPanelWidth = 360.0f;   // hard cap so very long messages wrap
constexpr float kMinPanelWidth = 150.0f;
constexpr float kTextWrapWidth = 320.0f;   // wrap width for message text
constexpr float kPad           = 10.0f;    // outer padding (default when headers are visible)
constexpr float kRowGap        = 3.0f;     // vertical gap between message rows
constexpr float kLineHeight    = 11.0f;    // flow-layout line height
constexpr float kWordGap       = 4.0f;     // horizontal gap between words/IDs
constexpr float kScrollDuration = 0.24f;

static constexpr ccColor3B kValidLevelColor   = { 90, 240, 90 };
static constexpr ccColor3B kInvalidLevelColor = { 155, 155, 155 };

// Vibrant streamer username color palette (Twitch / Kick / Streamlabs style)
static const ccColor3B kStreamerColors[] = {
    { 255, 75, 75 },    // Bright Red
    { 59, 130, 246 },   // Royal / Dodger Blue
    { 34, 197, 94 },    // Spring Green
    { 168, 85, 247 },   // Violet / Purple
    { 249, 115, 22 },   // Vibrant Orange
    { 234, 179, 8 },    // Amber / Gold
    { 6, 182, 212 },    // Cyan / Teal
    { 132, 204, 22 },   // Lime Green
    { 236, 72, 153 },   // Hot Pink
    { 56, 189, 248 },   // Sky Blue
    { 234, 88, 12 },    // Deep Orange
    { 16, 185, 129 },   // Emerald / Mint
    { 192, 132, 252 },  // Lavender
    { 244, 63, 94 },    // Rose
    { 20, 184, 166 },   // Dark Teal
    { 250, 204, 21 },   // Yellow
};

static ccColor3B getAuthorColor(std::string const& author) {
    uint32_t hash = 5381;
    for (unsigned char c : author) {
        hash = ((hash << 5) + hash) + static_cast<uint32_t>(static_cast<unsigned char>(std::tolower(c)));
    }
    constexpr size_t count = sizeof(kStreamerColors) / sizeof(kStreamerColors[0]);
    return kStreamerColors[hash % count];
}

// Realistic diffused drop shadow (emulating Photopea / Photoshop external drop shadow blur)
struct ShadowTap {
    float dx;
    float dy;
    GLubyte opacity;
};

static const ShadowTap kPhotopeaShadow[] = {
    {  0.5f, -1.2f,  90 }, // Core center shadow (120° light angle)
    {  0.5f, -0.6f,  45 }, // Up feather
    {  0.5f, -1.8f,  45 }, // Down feather
    { -0.1f, -1.2f,  45 }, // Left feather
    {  1.1f, -1.2f,  45 }, // Right feather
    {  1.0f, -1.7f,  30 }, // Down-right diagonal feather
    {  0.0f, -1.7f,  30 }, // Down-left diagonal feather
};

// Creates a natural clean text label with a realistic blurred external drop shadow
static CCNode* createShadowedLabel(
    std::string const& text,
    const char* font,
    float scale,
    ccColor3B color,
    float* outWidth = nullptr,
    float* outHeight = nullptr,
    bool isClickable = false,
    std::vector<CCLabelBMFont*>* outFadeLabels = nullptr,
    CCLabelBMFont** outBaseLabel = nullptr
) {
    auto* container = CCNode::create();
    container->ignoreAnchorPointForPosition(false);

    // Realistic diffused drop shadow taps (soft Gaussian-like falloff)
    for (auto const& tap : kPhotopeaShadow) {
        auto* shadow = CCLabelBMFont::create(text.c_str(), font);
        shadow->setScale(scale);
        shadow->setColor(ccc3(0, 0, 0));
        shadow->setOpacity(tap.opacity);
        shadow->setAnchorPoint(ccp(0.0f, 0.0f));
        shadow->setPosition(ccp(tap.dx, tap.dy));
        container->addChild(shadow);
        if (outFadeLabels) outFadeLabels->push_back(shadow);
    }

    // Main text label (clean, crisp, natural font weight - no artificial bold)
    auto* base = CCLabelBMFont::create(text.c_str(), font);
    base->setScale(scale);
    base->setColor(color);
    base->setAnchorPoint(ccp(0.0f, 0.0f));
    base->setPosition(ccp(0.0f, 0.0f));
    container->addChild(base);
    if (outFadeLabels) outFadeLabels->push_back(base);
    if (outBaseLabel) *outBaseLabel = base;

    float w = base->getContentSize().width * scale;
    float h = base->getContentSize().height * scale;
    container->setContentSize(CCSize(w, h));

    if (isClickable) {
        container->setAnchorPoint(ccp(0.5f, 0.5f));
    } else {
        container->setAnchorPoint(ccp(0.0f, 0.0f));
    }

    if (outWidth) *outWidth = w;
    if (outHeight) *outHeight = h;

    return container;
}

// Regex used to detect candidate level IDs inside a chat message.
// Matches a run of digits (optionally separated by commas, since people insert
// commas to dodge chat filters), starting and ending with a digit. Results are
// then validated: commas are stripped and only 6+ digit numbers count as IDs
// (so "100%", "1,234 likes", etc. are ignored).
static const std::regex kLevelIDRegex(R"(\b\d[\d,]*\d\b)");

// ---------------------------------------------------------------------------
// Data types
// ---------------------------------------------------------------------------

struct ChatMessage {
    std::string id;
    std::string author;
    std::string channelId;
    std::string text;
    std::string publishedAt;
};

struct UserBanEvent {
    std::string channelId;
    std::string userName;
    std::string publishedAt;
};

struct FetchResult {
    std::vector<ChatMessage> newMessages;
    std::vector<std::string> deletedMessageIds;
    std::vector<UserBanEvent> bannedUsers;
    std::string status;     // short human-readable state ("Connected", errors…)
    uint64_t suggestedPollIntervalMs = 0;
};

// A snapshot of config read on the main thread, consumed by network coroutines.
struct Config {
    std::string provider;
    std::string videoId;
    std::string chatId;
    std::string apiKey;
    std::string twitchChannel;
    std::string twitchUsername;
    std::string twitchOAuthToken;
    std::string kickChannel;
    double pollInterval;
};

// ---------------------------------------------------------------------------
// Message tokenization (splits text into words + clickable level IDs)
// ---------------------------------------------------------------------------

enum class ChatTokenType { Word, LevelID, Newline };

struct Token {
    ChatTokenType type = ChatTokenType::Word;
    std::string text;
};

static void appendWords(std::vector<Token>& out, std::string const& chunk) {
    std::string cur;
    for (char c : chunk) {
        if (c == '\r') {
            continue;
        } else if (c == '\n') {
            if (!cur.empty()) {
                out.push_back(Token{ChatTokenType::Word, cur});
                cur.clear();
            }
            out.push_back(Token{ChatTokenType::Newline, "\n"});
        } else if (c == ' ' || c == '\t') {
            if (!cur.empty()) {
                out.push_back(Token{ChatTokenType::Word, cur});
                cur.clear();
            }
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty())
        out.push_back(Token{ChatTokenType::Word, cur});
}

static std::string stripCommas(std::string const& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s)
        if (c != ',')
            out.push_back(c);
    return out;
}

static std::vector<Token> tokenizeMessage(std::string const& text) {
    std::vector<Token> out;
    size_t pos = 0;
    for (std::sregex_iterator it(text.begin(), text.end(), kLevelIDRegex), end;
         it != end; ++it) {
        size_t start = static_cast<size_t>(it->position());
        size_t len   = static_cast<size_t>(it->length());
        if (start > pos)
            appendWords(out, text.substr(pos, start - pos));

        std::string raw      = it->str();
        std::string stripped = stripCommas(raw);

        if (stripped.size() >= 6) {
            try {
                (void)std::stoi(stripped);   // out of int range => not a GD level ID
                out.push_back(Token{ChatTokenType::LevelID, stripped});
            }
            catch (std::exception const&) {
                out.push_back(Token{ChatTokenType::Word, raw});
            }
        } else {
            out.push_back(Token{ChatTokenType::Word, raw});
        }
        pos = start + len;
    }
    if (pos < text.size())
        appendWords(out, text.substr(pos));
    return out;
}

// ---------------------------------------------------------------------------
// Configuration (runs on the main thread)
// ---------------------------------------------------------------------------

Config readConfig() {
    Config c;
    c.provider     = Mod::get()->getSettingValue<std::string>("provider");
    c.videoId      = Mod::get()->getSettingValue<std::string>("video-id");
    c.chatId       = Mod::get()->getSettingValue<std::string>("chat-id");
    c.apiKey       = Mod::get()->getSettingValue<std::string>("api-key");
    c.twitchChannel = Mod::get()->getSettingValue<std::string>("twitch-channel");
    c.twitchUsername = Mod::get()->getSettingValue<std::string>("twitch-username");
    c.twitchOAuthToken = Mod::get()->getSettingValue<std::string>("twitch-oauth-token");
    c.kickChannel  = Mod::get()->getSettingValue<std::string>("kick-channel");
    c.pollInterval = Mod::get()->getSettingValue<double>("poll-interval");
    return c;
}

static std::string trim(std::string value) {
    auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

static std::string normalizeTwitchLogin(std::string value) {
    value = trim(std::move(value));
    if (!value.empty() && (value.front() == '#' || value.front() == '@'))
        value.erase(0, 1);
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

static bool isValidTwitchLogin(std::string const& value) {
    return !value.empty() && value.size() <= 25 && std::all_of(value.begin(), value.end(),
        [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}

static bool isValidKickSlug(std::string const& value) {
    return !value.empty() && std::all_of(value.begin(), value.end(),
        [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-'; });
}

static std::string normalizeTwitchToken(std::string value) {
    value = trim(std::move(value));
    if (value.starts_with("oauth:")) value.erase(0, 6);
    return value;
}

static bool containsIrcControlLineBreak(std::string const& value) {
    return std::any_of(value.begin(), value.end(), [](unsigned char c) {
        return c <= 0x20 || c == 0x7f;
    });
}

static std::string jsonString(matjson::Value const& value, std::string const& key,
                              std::string fallback = {}) {
    if (value.isObject() && value.contains(key))
        return value[key].asString().unwrapOr(std::move(fallback));
    return fallback;
}

static std::string jsonId(matjson::Value const& value, std::string const& key) {
    if (!value.isObject() || !value.contains(key)) return {};
    auto const& field = value[key];
    if (auto text = field.asString()) return text.unwrap();
    if (auto number = field.asInt()) return fmt::to_string(number.unwrap());
    return {};
}

// Decode the small escape set used by IRCv3 tag values.
static std::string unescapeIrcTag(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] != '\\' || i + 1 >= value.size()) {
            out.push_back(value[i]);
            continue;
        }
        switch (value[++i]) {
            case 's': out.push_back(' '); break;
            case ':': out.push_back(';'); break;
            case '\\': out.push_back('\\'); break;
            case 'r': out.push_back('\r'); break;
            case 'n': out.push_back('\n'); break;
            default: out.push_back(value[i]); break;
        }
    }
    return out;
}

static void parseTwitchLine(std::string line, std::vector<ChatMessage>& messages,
                            std::vector<std::string>& replies, bool& authenticated,
                            bool& authenticationFailed, bool& reconnectRequested) {
    std::unordered_map<std::string, std::string> tags;
    if (!line.empty() && line.back() == '\r') line.pop_back();

    if (!line.empty() && line.front() == '@') {
        auto end = line.find(' ');
        if (end == std::string::npos) return;
        std::string_view rawTags(line.data() + 1, end - 1);
        size_t pos = 0;
        while (pos <= rawTags.size()) {
            auto next = rawTags.find(';', pos);
            auto tag = rawTags.substr(pos, next == std::string_view::npos ? rawTags.size() - pos : next - pos);
            auto equal = tag.find('=');
            tags[std::string(tag.substr(0, equal))] = equal == std::string_view::npos
                ? std::string{} : unescapeIrcTag(tag.substr(equal + 1));
            if (next == std::string_view::npos) break;
            pos = next + 1;
        }
        line.erase(0, end + 1);
    }

    std::string author;
    if (!line.empty() && line.front() == ':') {
        auto end = line.find(' ');
        if (end == std::string::npos) return;
        auto prefix = line.substr(1, end - 1);
        auto bang = prefix.find('!');
        author = prefix.substr(0, bang);
        line.erase(0, end + 1);
    }

    auto commandEnd = line.find(' ');
    auto command = line.substr(0, commandEnd);
    auto rest = commandEnd == std::string::npos ? std::string{} : line.substr(commandEnd + 1);
    if (command == "PING") {
        auto pingPayload = rest.find(':');
        replies.push_back("PONG " + (pingPayload == std::string::npos ? rest : rest.substr(pingPayload)) + "\r\n");
        return;
    }
    if (command == "001") {
        authenticated = true;
        return;
    }
    if (command == "NOTICE" &&
        (rest.find("Login authentication failed") != std::string::npos ||
         rest.find("Improperly formatted auth") != std::string::npos)) {
        authenticationFailed = true;
        return;
    }
    if (command == "RECONNECT") {
        reconnectRequested = true;
        return;
    }
    if (command != "PRIVMSG") return;
    auto trailing = rest.find(" :");
    if (trailing == std::string::npos) return;

    ChatMessage message;
    if (auto it = tags.find("id"); it != tags.end()) message.id = it->second;
    if (auto it = tags.find("display-name"); it != tags.end() && !it->second.empty()) author = it->second;
    message.author = author.empty() ? "Viewer" : author;
    message.text = rest.substr(trailing + 2);
    if (auto it = tags.find("tmi-sent-ts"); it != tags.end()) message.publishedAt = it->second;
    if (!message.text.empty()) messages.push_back(std::move(message));
}

static void parseTwitchFrame(std::string const& frame, std::vector<ChatMessage>& messages,
                             std::vector<std::string>& replies, bool& authenticated,
                             bool& authenticationFailed, bool& reconnectRequested) {
    size_t start = 0;
    while (start < frame.size()) {
        auto end = frame.find('\n', start);
        auto line = frame.substr(start, end == std::string::npos ? std::string::npos : end - start);
        parseTwitchLine(std::move(line), messages, replies, authenticated,
                        authenticationFailed, reconnectRequested);
        if (end == std::string::npos) break;
        start = end + 1;
    }
}

static std::vector<ChatMessage> parseKickFrame(std::string const& frame) {
    std::vector<ChatMessage> messages;
    auto parsed = matjson::parse(frame);
    if (!parsed || !parsed.unwrap().isObject()) return messages;
    auto root = parsed.unwrap();
    auto event = jsonString(root, "event");
    if (event == "pusher:ping") {
        // Kick uses the same application-level Pusher ping/pong protocol.
        // The socket response is sent by the caller after parsing.
        return messages;
    }
    if (event != "App\\Events\\ChatMessageEvent" &&
        event != "App\\Events\\ChatMessageSentEvent" &&
        event != "ChatMessageEvent" && event != "ChatMessageSentEvent") return messages;

    matjson::Value payload;
    if (root.contains("data")) {
        auto const& data = root["data"];
        if (auto json = data.asString()) {
            auto inner = matjson::parse(json.unwrap());
            if (inner) payload = inner.unwrap();
        } else if (data.isObject()) {
            payload = data;
        }
    }
    if (!payload.isObject()) return messages;

    auto sender = payload.contains("sender") ? payload["sender"] : matjson::Value::object();
    ChatMessage message;
    message.id = jsonId(payload, "id");
    if (message.id.empty()) message.id = jsonId(payload, "message_id");
    message.author = jsonString(sender, "username", "Viewer");
    message.text = jsonString(payload, "content");
    message.publishedAt = jsonString(payload, "created_at");
    if (!message.text.empty()) messages.push_back(std::move(message));
    return messages;
}

struct StreamEvent {
    std::vector<ChatMessage> messages;
    std::string status;
    bool authenticationFailed = false;
    bool reconnectRequested = false;
};

struct StreamConnection {
    std::atomic<bool> stop{false};
    std::atomic<bool> finished{false};
    std::mutex eventsMutex;
    std::condition_variable eventsChanged;
    std::deque<StreamEvent> events;
    std::string provider;
    std::string channel;
    std::string username;
    std::string oauthToken;
    CURL* curl = nullptr;
    std::mutex curlMutex;
};

static void queueStreamEvent(std::shared_ptr<StreamConnection> const& connection,
                             StreamEvent event) {
    std::lock_guard lock(connection->eventsMutex);
    connection->events.push_back(std::move(event));
    connection->eventsChanged.notify_one();
}

static bool sendWebSocketText(StreamConnection& connection, std::string const& message) {
    size_t offset = 0;
    auto retryDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (offset < message.size() && !connection.stop.load(std::memory_order_relaxed)) {
        std::lock_guard curlLock(connection.curlMutex);
        if (!connection.curl) return false;
        size_t sent = 0;
        auto result = curl_ws_send(connection.curl, message.data() + offset, message.size() - offset,
                                   &sent, 0, CURLWS_TEXT);
        offset += sent;
        if (result == CURLE_AGAIN) {
            if (std::chrono::steady_clock::now() >= retryDeadline) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        if (result != CURLE_OK) return false;
    }
    return offset == message.size();
}

static void runStreamConnection(std::shared_ptr<StreamConnection> connection) {
    static std::once_flag curlInitFlag;
    static CURLcode curlInitResult = CURLE_FAILED_INIT;
    std::call_once(curlInitFlag, [] {
        curlInitResult = curl_global_init(CURL_GLOBAL_DEFAULT);
    });

    auto finish = [&] {
        connection->finished.store(true, std::memory_order_release);
    };
    if (curlInitResult != CURLE_OK) {
        queueStreamEvent(connection, {{}, "Unable to initialize the chat network connection."});
        finish();
        return;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        queueStreamEvent(connection, {{}, "Unable to initialize the chat network connection."});
        finish();
        return;
    }
    {
        std::lock_guard curlLock(connection->curlMutex);
        connection->curl = curl;
    }

    std::string url;
    curl_slist* headers = nullptr;
    if (connection->provider == "twitch") {
        url = "wss://irc-ws.chat.twitch.tv:443";
    } else {
        url = "wss://ws-us2.pusher.com/app/32cbd69e4b950bf97679?protocol=7&client=js&version=8.4.0-rc2&flash=false";
        headers = curl_slist_append(headers, "Origin: https://kick.com");
    }

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 20000L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/131.0.0.0 Safari/537.36");
    if (headers) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    auto result = curl_easy_perform(curl);
    if (headers) curl_slist_free_all(headers);
    if (result != CURLE_OK || connection->stop.load(std::memory_order_relaxed)) {
        if (!connection->stop.load(std::memory_order_relaxed))
            queueStreamEvent(connection, {{}, fmt::format("{} chat connection failed; reconnecting...",
                connection->provider == "twitch" ? "Twitch" : "KICK")});
        {
            std::lock_guard curlLock(connection->curlMutex);
            connection->curl = nullptr;
        }
        curl_easy_cleanup(curl);
        finish();
        return;
    }

    if (connection->provider == "twitch") {
        bool sent = sendWebSocketText(*connection, "CAP REQ :twitch.tv/tags twitch.tv/commands\r\n") &&
            sendWebSocketText(*connection, "PASS oauth:" + connection->oauthToken + "\r\n") &&
            sendWebSocketText(*connection, "NICK " + connection->username + "\r\n") &&
            sendWebSocketText(*connection, "JOIN #" + connection->channel + "\r\n");
        if (!sent && !connection->stop.load(std::memory_order_relaxed)) {
            queueStreamEvent(connection, {{}, "Twitch chat connection failed; reconnecting..."});
            {
                std::lock_guard curlLock(connection->curlMutex);
                connection->curl = nullptr;
            }
            curl_easy_cleanup(curl);
            finish();
            return;
        }
        queueStreamEvent(connection, {{}, "Authenticating to Twitch chat..."});
    } else {
        queueStreamEvent(connection, {{}, "Connected to KICK; joining chat..."});
    }

    std::string partialMessage;
    int textFrameType = 0;
    std::array<char, 8192> buffer{};
    bool reconnectRequested = false;
    while (!connection->stop.load(std::memory_order_relaxed) && !reconnectRequested) {
        size_t received = 0;
        const curl_ws_frame* frameInfo = nullptr;
        {
            std::lock_guard curlLock(connection->curlMutex);
            if (!connection->curl) break;
            result = curl_ws_recv(connection->curl, buffer.data(), buffer.size(), &received, &frameInfo);
        }
        if (result == CURLE_AGAIN) {
            std::unique_lock eventLock(connection->eventsMutex);
            connection->eventsChanged.wait_for(eventLock, std::chrono::milliseconds(20), [&] {
                return connection->stop.load(std::memory_order_relaxed);
            });
            continue;
        }
        if (result != CURLE_OK || !frameInfo) break;
        if (frameInfo->flags & CURLWS_CLOSE) break;
        if (frameInfo->flags & (CURLWS_PING | CURLWS_PONG)) continue;

        if (frameInfo->flags & CURLWS_TEXT) {
            textFrameType = CURLWS_TEXT;
        } else if (frameInfo->flags & CURLWS_BINARY) {
            textFrameType = CURLWS_BINARY;
        }
        if (textFrameType == CURLWS_TEXT) {
            partialMessage.append(buffer.data(), received);
            if (frameInfo->bytesleft != 0 || (frameInfo->flags & CURLWS_CONT)) continue;
        } else {
            partialMessage.clear();
            textFrameType = 0;
            continue;
        }

        StreamEvent event;
        if (connection->provider == "twitch") {
            bool authenticated = false;
            bool authenticationFailed = false;
            std::vector<std::string> replies;
            parseTwitchFrame(partialMessage, event.messages, replies, authenticated,
                             authenticationFailed, reconnectRequested);
            if (authenticated) event.status = "Connected to Twitch chat.";
            if (authenticationFailed) {
                event.status = "Twitch authentication failed; check login and chat:read token.";
                event.authenticationFailed = true;
            }
            for (auto const& reply : replies) {
                if (!sendWebSocketText(*connection, reply)) {
                    reconnectRequested = true;
                    break;
                }
            }
        } else {
            auto parsed = matjson::parse(partialMessage);
            if (parsed && parsed.unwrap().isObject()) {
                auto root = parsed.unwrap();
                auto name = jsonString(root, "event");
                if (name == "pusher:connection_established") {
                    auto subscribe = fmt::format(
                        R"({{"event":"pusher:subscribe","data":{{"auth":"","channel":"chatrooms.{}.v2"}}}})",
                        connection->channel);
                    if (!sendWebSocketText(*connection, subscribe))
                        reconnectRequested = true;
                    event.status = "Connected to KICK; joining chat...";
                } else if (name == "pusher_internal:subscription_succeeded") {
                    event.status = "Connected to KICK chat.";
                } else if (name == "pusher:ping") {
                    if (!sendWebSocketText(*connection, R"({"event":"pusher:pong","data":{}})"))
                        reconnectRequested = true;
                } else if (name == "pusher:error") {
                    event.status = "KICK chat subscription failed; reconnecting...";
                    reconnectRequested = true;
                } else {
                    event.messages = parseKickFrame(partialMessage);
                }
            }
        }

        if (!event.status.empty() || !event.messages.empty() || event.authenticationFailed)
            queueStreamEvent(connection, std::move(event));
        if (reconnectRequested) {
            connection->stop.store(true, std::memory_order_relaxed);
            break;
        }
        partialMessage.clear();
        textFrameType = 0;
    }

    if (!connection->stop.load(std::memory_order_relaxed)) {
        queueStreamEvent(connection, {{}, fmt::format("{} chat disconnected; reconnecting...",
            connection->provider == "twitch" ? "Twitch" : "KICK"), false, reconnectRequested});
    }
    {
        std::lock_guard curlLock(connection->curlMutex);
        connection->curl = nullptr;
    }
    curl_easy_cleanup(curl);
    finish();
}

// ---------------------------------------------------------------------------
// YouTube Data API v3 helpers (coroutines, run off the main thread)
// ---------------------------------------------------------------------------

// Extracts a YouTube video ID from any common input form, so users can paste
// whatever they have copied instead of trimming it manually:
//   "dQw4w9WgXcQ"
//   "https://www.youtube.com/watch?v=dQw4w9WgXcQ"
//   "https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=120s"
//   "https://youtu.be/dQw4w9WgXcQ"
//   "https://www.youtube.com/live/dQw4w9WgXcQ"
static std::string extractVideoId(std::string input) {
    // Trim surrounding whitespace.
    size_t b = input.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = input.find_last_not_of(" \t\r\n");
    input = input.substr(b, e - b + 1);

    // Bare ID: no URL characters present; return as-is.
    if (input.find_first_of("/?&.=") == std::string::npos)
        return input;

    // "<anything>?v=ID" (watch URL, any host).
    if (auto p = input.find("v="); p != std::string::npos) {
        auto start = p + 2;
        auto end = input.find_first_of("&# ", start);
        return input.substr(start, end == std::string::npos ? std::string::npos : end - start);
    }

    // "youtu.be/ID", "/live/ID", "/shorts/ID", "/embed/ID".
    const std::array<std::string_view, 4> prefixes = {
        "youtu.be/", "/live/", "/shorts/", "/embed/"
    };
    for (auto pat : prefixes) {
        if (auto p = input.find(pat); p != std::string::npos) {
            auto start = p + pat.size();
            auto end = input.find_first_of("&#? /", start);
            return input.substr(start, end == std::string::npos ? std::string::npos : end - start);
        }
    }

    return "";
}

static arc::Future<Result<std::string, std::string>> resolveChatId(Config const& cfg) {
    auto videoId = extractVideoId(cfg.videoId);
    if (videoId.empty())
        co_return Err("Could not parse a video ID from that input. (ID like \"dQw4w9WgXcQ\" or a full YouTube link)");

    auto url = fmt::format(
        "https://www.googleapis.com/youtube/v3/videos?part=liveStreamingDetails&id={}&key={}",
        videoId, cfg.apiKey);

    web::WebRequest req;
    auto res = co_await req.get(url);
    if (!res.ok()) {
        std::string errDetail;
        auto parsed = matjson::parse(res.string().unwrapOr("{}"));
        if (parsed) {
            auto root = parsed.unwrap();
            if (root.contains("error") && root["error"].contains("message")) {
                errDetail = root["error"]["message"].asString().unwrapOr("");
            }
        }
        if (!errDetail.empty()) {
            co_return Err(fmt::format("YouTube error (HTTP {}): {}", res.code(), errDetail));
        }
        co_return Err(fmt::format("YouTube request failed (HTTP {})", res.code()));
    }

    auto parsed = matjson::parse(res.string().unwrapOr("{}"));
    if (!parsed)
        co_return Err("Invalid JSON from YouTube.");

    auto root = parsed.unwrap();
    if (root.contains("error")) {
        std::string msg = "unknown";
        if (root["error"].contains("message"))
            msg = root["error"]["message"].asString().unwrapOr("unknown");
        co_return Err(fmt::format("YouTube API error: {}", msg));
    }

    if (!root.contains("items") || !root["items"].isArray() || root["items"].size() == 0)
        co_return Err("No live stream found for that video (is it public and live?).");

    auto const& item = root["items"][0];
    if (!item.contains("liveStreamingDetails"))
        co_return Err("That video is not a live stream.");

    auto const& details = item["liveStreamingDetails"];
    if (!details.contains("activeLiveChatId")) {
        if (details.contains("actualEndTime"))
            co_return Err("That stream has already ended (chat is only readable while live).");
        co_return Err("Live chat is not active for that stream (it may have chat disabled).");
    }

    auto id = details["activeLiveChatId"].asString();
    if (!id)
        co_return Err("Failed to read the live chat id.");
    co_return Ok(id.unwrap());
}

static arc::Future<Result<int64_t, std::string>> resolveKickChatroom(Config const& cfg) {
    auto channel = trim(cfg.kickChannel);
    if (channel.empty())
        co_return Err("Not configured: set a KICK Channel slug.");
    if (!isValidKickSlug(channel))
        co_return Err("KICK Channel must be a valid channel slug.");

    auto url = fmt::format("https://kick.com/api/v2/channels/{}", channel);
    web::WebRequest req;
    auto res = co_await req.header("Origin", "https://kick.com")
        .userAgent("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36")
        .timeout(std::chrono::seconds(20))
        .get(url);
    if (!res.ok())
        co_return Err(fmt::format("KICK channel lookup failed (HTTP {}).", res.code()));

    auto parsed = matjson::parse(res.string().unwrapOr("{}"));
    if (!parsed || !parsed.unwrap().isObject())
        co_return Err("Invalid JSON from KICK channel lookup.");

    auto root = parsed.unwrap();
    if (!root.contains("chatroom") || !root["chatroom"].isObject())
        co_return Err("KICK did not return a chatroom for that channel.");

    auto id = jsonId(root["chatroom"], "id");
    if (id.empty())
        co_return Err("KICK did not return a valid chatroom ID.");
    try {
        auto chatroomId = std::stoll(id);
        if (chatroomId > 0) co_return Ok(chatroomId);
    } catch (...) {}
    co_return Err("KICK returned an invalid chatroom ID.");
}

static arc::Future<Result<FetchResult, std::string>> fetchChatMessages(
    Config const& cfg, std::string const& chatId, std::string& pageToken)
{
    FetchResult out;

    std::string url = fmt::format(
        "https://www.googleapis.com/youtube/v3/liveChat/messages?part=snippet,authorDetails&liveChatId={}&key={}",
        chatId, cfg.apiKey);
    if (!pageToken.empty())
        url += "&pageToken=" + pageToken;

    web::WebRequest req;
    auto res = co_await req.get(url);
    if (!res.ok()) {
        std::string errDetail;
        auto parsed = matjson::parse(res.string().unwrapOr("{}"));
        if (parsed) {
            auto root = parsed.unwrap();
            if (root.contains("error") && root["error"].contains("message")) {
                errDetail = root["error"]["message"].asString().unwrapOr("");
            }
        }
        if (!errDetail.empty()) {
            co_return Err(fmt::format("YouTube error (HTTP {}): {}", res.code(), errDetail));
        }
        co_return Err(fmt::format("Chat request failed (HTTP {})", res.code()));
    }

    auto parsed = matjson::parse(res.string().unwrapOr("{}"));
    if (!parsed)
        co_return Err("Invalid JSON from the chat endpoint.");

    auto root = parsed.unwrap();
    if (root.contains("error")) {
        std::string msg = "unknown";
        if (root["error"].contains("message"))
            msg = root["error"]["message"].asString().unwrapOr("unknown");
        co_return Err(fmt::format("YouTube API error: {}", msg));
    }

    if (root.contains("pollingIntervalMillis")) {
        if (auto ms = root["pollingIntervalMillis"].asInt()) {
            out.suggestedPollIntervalMs = static_cast<uint64_t>(ms.unwrap());
        }
    }

    // Always advance pagination forward monotonically
    if (root.contains("nextPageToken")) {
        if (auto tok = root["nextPageToken"].asString())
            pageToken = tok.unwrap();
    }

    if (root.contains("items") && root["items"].isArray()) {
        auto items = root["items"].asArray();
        if (items) {
            for (auto const& it : items.unwrap()) {
                std::string itemId = it.contains("id") ? it["id"].asString().unwrapOr("") : "";

                std::string type = "textMessageEvent";
                if (it.contains("snippet") && it["snippet"].contains("type")) {
                    type = it["snippet"]["type"].asString().unwrapOr("textMessageEvent");
                }

                // 1. Message deleted event
                if (type == "messageDeletedEvent") {
                    if (it.contains("snippet") && it["snippet"].contains("messageDeletedDetails")) {
                        auto const& del = it["snippet"]["messageDeletedDetails"];
                        if (del.contains("deletedMessageId")) {
                            std::string delId = del["deletedMessageId"].asString().unwrapOr("");
                            if (!delId.empty()) out.deletedMessageIds.push_back(delId);
                        }
                    }
                    continue;
                }

                // 2. Message retracted event
                if (type == "messageRetractedEvent") {
                    if (it.contains("snippet") && it["snippet"].contains("messageRetractedDetails")) {
                        auto const& ret = it["snippet"]["messageRetractedDetails"];
                        if (ret.contains("retractedMessageId")) {
                            std::string retId = ret["retractedMessageId"].asString().unwrapOr("");
                            if (!retId.empty()) out.deletedMessageIds.push_back(retId);
                        }
                    }
                    continue;
                }

                // 3. User banned / hidden event
                if (type == "userBannedEvent") {
                    if (it.contains("snippet") && it["snippet"].contains("userBannedDetails")) {
                        auto const& ban = it["snippet"]["userBannedDetails"];
                        UserBanEvent banEvent;
                        if (it.contains("snippet") && it["snippet"].contains("publishedAt"))
                            banEvent.publishedAt = it["snippet"]["publishedAt"].asString().unwrapOr("");
                        if (ban.contains("bannedUserDetails")) {
                            auto const& user = ban["bannedUserDetails"];
                            if (user.contains("channelId"))
                                banEvent.channelId = user["channelId"].asString().unwrapOr("");
                            if (user.contains("displayName"))
                                banEvent.userName = user["displayName"].asString().unwrapOr("");
                        }
                        if (!banEvent.channelId.empty() || !banEvent.userName.empty())
                            out.bannedUsers.push_back(std::move(banEvent));
                    }
                    continue;
                }

                // Standard message
                ChatMessage msg;
                msg.id = itemId;
                if (it.contains("snippet") && it["snippet"].contains("publishedAt"))
                    msg.publishedAt = it["snippet"]["publishedAt"].asString().unwrapOr("");

                if (it.contains("authorDetails")) {
                    auto const& auth = it["authorDetails"];
                    if (auth.contains("displayName"))
                        msg.author = auth["displayName"].asString().unwrapOr("Viewer");
                    else
                        msg.author = "Viewer";
                    if (auth.contains("channelId"))
                        msg.channelId = auth["channelId"].asString().unwrapOr("");
                } else if (it.contains("snippet") && it["snippet"].contains("authorChannelId")) {
                    msg.channelId = it["snippet"]["authorChannelId"].asString().unwrapOr("");
                    msg.author = "Viewer";
                } else {
                    msg.author = "Viewer";
                }

                if (it.contains("snippet") && it["snippet"].contains("displayMessage"))
                    msg.text = it["snippet"]["displayMessage"].asString().unwrapOr("");

                if (msg.text.empty())
                    continue;

                out.newMessages.push_back(std::move(msg));
            }
        }
    }

    out.status = out.newMessages.empty() ? "Connected - waiting for messages..." : "Connected";
    co_return Ok(out);
}

static arc::Future<FetchResult> doFetch(Config const& cfg, std::string& chatId, std::string& pageToken) {
    FetchResult out;

    // Resolve the active chat id on first run only (or if it changed).
    if (chatId.empty()) {
        chatId = cfg.chatId;
        if (chatId.empty()) {
            if (cfg.videoId.empty()) {
                out.status = "Not configured: set a Video ID (or Live Chat ID).";
                co_return out;
            }
            if (cfg.apiKey.empty()) {
                out.status = "YouTube Data API key required (add it in settings).";
                co_return out;
            }
            auto resolved = co_await resolveChatId(cfg);
            if (!resolved) {
                out.status = resolved.unwrapErr();
                co_return out;
            }
            chatId = resolved.unwrap();
            pageToken.clear();
        }
    }

    if (cfg.apiKey.empty()) {
        out.status = "YouTube Data API key required (add it in settings).";
        co_return out;
    }

    auto fetched = co_await fetchChatMessages(cfg, chatId, pageToken);
    if (!fetched) {
        out.status = fetched.unwrapErr();
        co_return out;
    }
    co_return fetched.unwrap();
}

// ---------------------------------------------------------------------------
// The overlay
// ---------------------------------------------------------------------------

class LiveyChatOverlay : public CCLayer, public LevelManagerDelegate {
public:
    static LiveyChatOverlay* create();
    static LiveyChatOverlay* get() { return m_instance; }

    ~LiveyChatOverlay() override;

    void applyEnabled(bool on);
    void applyOpacity();
    void applyPosition();
    void applyVisibilityFlags();
    void relayout();
    void restartPolling();

    // LevelManagerDelegate: called when the requested level's metadata arrives.
    void loadLevelsFinished(cocos2d::CCArray* levels, char const* key) override;
    void loadLevelsFailed(char const* key) override;
    void loadLevelsFinished(cocos2d::CCArray* levels, char const* key, int type) override;
    void loadLevelsFailed(char const* key, int type) override;

private:
    bool init() override;

    // Networking -----------------------------------------------------------
    void startPolling();
    void stopPolling();
    arc::Future<void> pollLoop();
    void connectStreamSocket(Config const& cfg, int64_t kickChatroomId = 0);
    void closeStreamSocket();
    void processStreamEvents();

    // Rendering ------------------------------------------------------------
    void handleFetchResult(FetchResult const& f);
    struct LevelLabelEntry {
        int levelID = 0;
        CCLabelBMFont* label = nullptr;
    };
    CCNode* buildMessageRow(
        ChatMessage const& message,
        std::vector<CCLabelBMFont*>& fadeLabels,
        std::vector<LevelLabelEntry>& levelLabels);
    CCMenuItemSpriteExtra* buildIdItem(
        int levelID,
        std::vector<CCLabelBMFont*>& fadeLabels,
        std::vector<LevelLabelEntry>& levelLabels);
    void setStatus(std::string const& status);
    void queueLevelValidation(int levelID);
    void setLevelValidation(int levelID, bool valid);
    void setLevelName(int levelID, std::string const& name);
    void startNextLevelRequest();
    void finishLevelRequest();
    void removeAnimatedRow(CCNode* node);

    // Callbacks ------------------------------------------------------------
    void onLevelIDClicked(CCObject* sender);
    void openLevel(int levelID);
    void handleLevelsLoaded(cocos2d::CCArray* levels, char const* key);
    void handleLevelsFailed(char const* key);
    void restoreLevelManagerDelegate();
    void requestLevel(int levelID);

    // Members ---------------------------------------------------------------
    struct RowEntry {
        CCNode* node = nullptr;
        std::string messageId;
        std::string author;
        std::string channelId;
        std::string text;
        std::vector<CCLabelBMFont*> fadeLabels;
        std::vector<LevelLabelEntry> levelLabels;
        bool isNew = false;
    };

    struct LevelRequest {
        int levelID = 0;
        bool openLevelWhenLoaded = false;
        unsigned int networkRetries = 0;
    };

    CCLayerColor* m_bg      = nullptr;
    CCLabelBMFont* m_title  = nullptr;
    CCLabelBMFont* m_status = nullptr;
    CCNode* m_content       = nullptr;

    std::vector<RowEntry> m_rows;   // oldest at front (top), newest at back (bottom)
    std::unordered_map<std::string, std::string> m_bannedChannelIds;
    std::unordered_map<std::string, std::string> m_bannedUserNames;
    std::unordered_set<std::string> m_seenMessageIds;
    std::unordered_map<int, bool> m_levelIdValid;
    std::unordered_map<int, std::string> m_levelIdNames;
    std::unordered_set<int> m_queuedLevelValidations;
    std::deque<LevelRequest> m_levelRequestQueue;
    std::optional<LevelRequest> m_activeLevelRequest;
    std::string m_activeLevelRequestKey;
    bool m_animateRowsOnRelayout = false;

    LevelManagerDelegate* m_prevManagerDelegate = nullptr;

    arc::TaskHandle<void> m_pollTask;
    std::shared_ptr<StreamConnection> m_streamConnection;
    std::string m_streamProvider;
    std::string m_streamChannel;
    std::string m_lastKickChannel;
    std::string m_twitchUsername;
    std::string m_twitchOAuthToken;
    std::chrono::steady_clock::time_point m_streamRetryAt{};
    bool m_streamPausedForAuthError = false;
    bool m_streamNeedsReconnect = false;

    static LiveyChatOverlay* m_instance;
};

LiveyChatOverlay* LiveyChatOverlay::m_instance = nullptr;

LiveyChatOverlay::~LiveyChatOverlay() {
    this->stopPolling();
    if (m_instance == this) m_instance = nullptr;
}

LiveyChatOverlay* LiveyChatOverlay::create() {
    auto ret = new LiveyChatOverlay();
    if (ret && ret->init()) {
        ret->autorelease();
        m_instance = ret;
        return ret;
    }
    delete ret;
    return nullptr;
}

bool LiveyChatOverlay::init() {
    if (!CCLayer::init())
        return false;

    // Keep the layer anchored at its bottom-left corner; we position it
    // manually per the "position" setting so all four corners work.
    this->setAnchorPoint(ccp(0.0f, 0.0f));

    m_bg = CCLayerColor::create(ccc4(0, 0, 0, 140), kMaxPanelWidth, 100.0f);
    this->addChild(m_bg, -1);

    m_title = CCLabelBMFont::create("LIVE CHAT", "bigFont.fnt");
    m_title->setScale(0.55f);
    m_title->setAnchorPoint(ccp(0.0f, 1.0f));
    this->addChild(m_title);

    m_status = CCLabelBMFont::create("Not connected", "chatFont.fnt");
    m_status->setScale(0.4f);
    m_status->setAnchorPoint(ccp(0.0f, 1.0f));
    this->addChild(m_status);

    m_content = CCNode::create();
    m_content->ignoreAnchorPointForPosition(false);
    m_content->setAnchorPoint(ccp(0.0f, 0.0f));
    this->addChild(m_content);

    this->applyOpacity();
    this->applyVisibilityFlags();

    return true;
}

void LiveyChatOverlay::connectStreamSocket(Config const& cfg, int64_t kickChatroomId) {
    this->closeStreamSocket();
    m_streamProvider = cfg.provider;

    std::string url;
    if (cfg.provider == "twitch") {
        m_streamChannel = normalizeTwitchLogin(cfg.twitchChannel);
        m_twitchUsername = normalizeTwitchLogin(cfg.twitchUsername);
        m_twitchOAuthToken = normalizeTwitchToken(cfg.twitchOAuthToken);
        if (m_streamChannel.empty() || m_twitchUsername.empty() || m_twitchOAuthToken.empty()) {
            this->setStatus("Twitch setup required: channel, login, and chat:read token.");
            return;
        }
        if (!isValidTwitchLogin(m_streamChannel) || !isValidTwitchLogin(m_twitchUsername)) {
            this->setStatus("Twitch channel and login must be valid Twitch login names.");
            return;
        }
        if (containsIrcControlLineBreak(m_streamChannel) ||
            containsIrcControlLineBreak(m_twitchUsername) ||
            containsIrcControlLineBreak(m_twitchOAuthToken)) {
            this->setStatus("Twitch settings cannot contain whitespace or control characters.");
            return;
        }
    } else if (cfg.provider == "kick") {
        auto channel = trim(cfg.kickChannel);
        if (!isValidKickSlug(channel)) {
            this->setStatus("Not configured: set a valid KICK Channel slug.");
            return;
        }
        if (kickChatroomId <= 0) {
            this->setStatus("KICK channel lookup failed.");
            return;
        }
        m_streamChannel = fmt::to_string(kickChatroomId);
    } else {
        return;
    }

    auto connection = std::make_shared<StreamConnection>();
    connection->provider = cfg.provider;
    connection->channel = m_streamChannel;
    connection->username = m_twitchUsername;
    connection->oauthToken = m_twitchOAuthToken;
    m_streamConnection = connection;
    async::runtime().spawnBlocking<void>([connection = std::move(connection)] {
        try {
            runStreamConnection(connection);
        } catch (std::exception const& error) {
            queueStreamEvent(connection, {{}, fmt::format("Chat connection failed: {}", error.what())});
            connection->finished.store(true, std::memory_order_release);
        } catch (...) {
            queueStreamEvent(connection, {{}, "Chat connection failed unexpectedly."});
            connection->finished.store(true, std::memory_order_release);
        }
    });
    this->setStatus(fmt::format("Connecting to {} chat...", cfg.provider == "twitch" ? "Twitch" : "KICK"));
}

void LiveyChatOverlay::closeStreamSocket() {
    if (m_streamConnection)
        m_streamConnection->stop.store(true, std::memory_order_relaxed);
    m_streamConnection.reset();
}

void LiveyChatOverlay::processStreamEvents() {
    auto connection = m_streamConnection;
    if (!connection) return;

    std::deque<StreamEvent> events;
    {
        std::lock_guard lock(connection->eventsMutex);
        events.swap(connection->events);
    }

    for (auto& event : events) {
        if (!event.status.empty()) this->setStatus(event.status);
        if (event.authenticationFailed) {
            m_streamPausedForAuthError = true;
            m_streamNeedsReconnect = false;
            this->closeStreamSocket();
            continue;
        }
        if (event.reconnectRequested && !m_streamNeedsReconnect) {
            m_streamNeedsReconnect = true;
            m_streamRetryAt = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        }
        if (!event.messages.empty()) {
            FetchResult result;
            result.newMessages = std::move(event.messages);
            this->handleFetchResult(result);
        }
    }

    if (connection->finished.load(std::memory_order_acquire) &&
        m_streamConnection == connection && !m_streamPausedForAuthError) {
        if (!m_streamNeedsReconnect) {
            m_streamNeedsReconnect = true;
            m_streamRetryAt = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        }
    }
}

// --- Networking ------------------------------------------------------------

void LiveyChatOverlay::startPolling() {
    this->stopPolling();
    m_streamPausedForAuthError = false;
    m_streamNeedsReconnect = true;
    auto self = this;
    m_pollTask = async::spawn([self]() -> arc::Future<void> {
        co_await self->pollLoop();
    });
    m_pollTask.setName("liveychat-poll");
}

void LiveyChatOverlay::stopPolling() {
    if (m_pollTask) {
        m_pollTask.abort();
        m_pollTask = {};
    }
    this->closeStreamSocket();
}

arc::Future<void> LiveyChatOverlay::pollLoop() {
    std::string chatId;     // resolved once per polling session
    std::string pageToken;

    while (true) {
        double delay = 5.0;
        try {
            auto cfg = co_await async::waitForMainThread<Config>([] { return readConfig(); });
            if (!cfg)
                co_return;

            if (cfg->provider == "twitch" || cfg->provider == "kick") {
                co_await async::waitForMainThread<void>([this] {
                    this->processStreamEvents();
                });
                auto reconnect = co_await async::waitForMainThread<bool>([this, cfg = *cfg] {
                    if (m_streamPausedForAuthError) return false;
                    bool mustConnect = m_streamNeedsReconnect ||
                        cfg.provider != m_streamProvider ||
                        (cfg.provider == "twitch" &&
                             (normalizeTwitchLogin(cfg.twitchChannel) != m_streamChannel ||
                             normalizeTwitchLogin(cfg.twitchUsername) != m_twitchUsername ||
                             normalizeTwitchToken(cfg.twitchOAuthToken) != m_twitchOAuthToken)) ||
                        (cfg.provider == "kick" &&
                            trim(cfg.kickChannel) != m_lastKickChannel);
                    if (mustConnect && std::chrono::steady_clock::now() < m_streamRetryAt)
                        return false;
                    if (!mustConnect && m_streamConnection &&
                        !m_streamConnection->finished.load(std::memory_order_acquire))
                        return false;
                    return mustConnect;
                });
                if (!reconnect) {
                    co_await arc::sleep(asp::Duration::fromMillis(250));
                    continue;
                }
                if (*reconnect) {
                    auto kickChatroomId = int64_t{0};
                    if (cfg->provider == "kick") {
                        auto resolved = co_await resolveKickChatroom(*cfg);
                        if (!resolved) {
                            auto status = resolved.unwrapErr();
                            co_await async::waitForMainThread<void>([this, status = std::move(status)] {
                                this->setStatus(status);
                                this->closeStreamSocket();
                                m_streamNeedsReconnect = false;
                            });
                            delay = std::max(cfg->pollInterval, 15.0);
                            co_await arc::sleep(asp::Duration::fromMillis(static_cast<std::uint64_t>(delay * 1000.0)));
                            co_await async::waitForMainThread<void>([this] {
                                m_streamNeedsReconnect = true;
                            });
                            continue;
                        }
                        kickChatroomId = resolved.unwrap();
                    }
                    co_await async::waitForMainThread<void>([this, cfg = *cfg, kickChatroomId] {
                        this->connectStreamSocket(cfg, kickChatroomId);
                        if (cfg.provider == "kick") m_lastKickChannel = trim(cfg.kickChannel);
                        m_streamNeedsReconnect = false;
                        m_streamRetryAt = {};
                    });
                }
                delay = std::min(cfg->pollInterval, 0.25);
                co_await arc::sleep(asp::Duration::fromMillis(static_cast<std::uint64_t>(delay * 1000.0)));
                continue;
            }

            auto hasStreamConnection = co_await async::waitForMainThread<bool>([this] {
                return static_cast<bool>(m_streamConnection);
            });
            if (hasStreamConnection && *hasStreamConnection)
                co_await async::waitForMainThread<void>([this] { this->closeStreamSocket(); });

            auto fetch = co_await doFetch(*cfg, chatId, pageToken);

            if (fetch.suggestedPollIntervalMs > 0) {
                double suggestedSec = static_cast<double>(fetch.suggestedPollIntervalMs) / 1000.0;
                delay = std::max(cfg->pollInterval, suggestedSec);
            } else {
                delay = cfg->pollInterval;
            }

            co_await async::waitForMainThread<void>([this, f = std::move(fetch)]() mutable {
                this->setStatus(f.status);
                this->handleFetchResult(f);
            });
        }
        catch (std::exception const& e) {
            log::warn("LiveyChat poll error: {}", e.what());
            delay = 5.0;
        }

        co_await arc::sleep(asp::Duration::fromMillis(static_cast<std::uint64_t>(delay * 1000.0)));
    }
    co_return;
}

// --- Settings --------------------------------------------------------------

void LiveyChatOverlay::applyEnabled(bool on) {
    this->setVisible(on);
    if (on) {
        this->startPolling();
    } else {
        this->stopPolling();
    }
}

void LiveyChatOverlay::applyOpacity() {
    double op = Mod::get()->getSettingValue<double>("opacity");
    if (m_bg)
        m_bg->setOpacity(static_cast<GLubyte>(255.0 * op));
}

void LiveyChatOverlay::applyVisibilityFlags() {
    if (m_title)
        m_title->setVisible(Mod::get()->getSettingValue<bool>("show-title"));
    if (m_status)
        m_status->setVisible(Mod::get()->getSettingValue<bool>("show-status"));
    this->applyPosition();
}

void LiveyChatOverlay::applyPosition() {
    this->relayout();
    auto vs = CCDirector::sharedDirector()->getWinSize();
    float margin = 16.0f;

    std::string pos = Mod::get()->getSettingValue<std::string>("position");
    if (pos.empty()) pos = "top-right";

    float w = this->getContentSize().width;
    float h = this->getContentSize().height;

    CCPoint p;
    if (pos == "top-left")            p = ccp(margin, vs.height - margin - h);
    else if (pos == "bottom-right")   p = ccp(vs.width - margin - w, margin);
    else if (pos == "bottom-left")    p = ccp(margin, margin);
    else                              p = ccp(vs.width - margin - w, vs.height - margin - h); // top-right

    this->setPosition(p);
}

void LiveyChatOverlay::restartPolling() {
    if (this->isVisible())
        this->startPolling();
}

// --- Rendering -------------------------------------------------------------

void LiveyChatOverlay::handleFetchResult(FetchResult const& f) {
    bool changed = false;
    std::vector<RowEntry> rowsToAnimateOut;

    // 1. Remove deleted messages by message ID
    for (auto const& delId : f.deletedMessageIds) {
        auto it = std::find_if(m_rows.begin(), m_rows.end(), [&](RowEntry const& r) {
            return !r.messageId.empty() && r.messageId == delId;
        });
        if (it != m_rows.end()) {
            it->node->removeFromParentAndCleanup(true);
            m_rows.erase(it);
            changed = true;
        }
        if (!delId.empty()) {
            m_seenMessageIds.insert(delId);
        }
    }

    // 2. Remember ban events and immediately purge the user's visible messages.
    for (auto const& ban : f.bannedUsers) {
        if (!ban.channelId.empty()) m_bannedChannelIds[ban.channelId] = ban.publishedAt;
        if (!ban.userName.empty()) m_bannedUserNames[ban.userName] = ban.publishedAt;
    }

    if (!f.bannedUsers.empty()) {
        auto it = m_rows.begin();
        while (it != m_rows.end()) {
            bool isBanned = false;
            if (!it->channelId.empty() && m_bannedChannelIds.count(it->channelId)) isBanned = true;
            if (!it->author.empty() && m_bannedUserNames.count(it->author)) isBanned = true;
            if (isBanned) {
                if (!it->messageId.empty()) m_seenMessageIds.insert(it->messageId);
                it->node->removeFromParentAndCleanup(true);
                it = m_rows.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
    }

    // 3. Add new messages (deduplicated against all previously seen messages)
    int64_t maxRaw = Mod::get()->getSettingValue<int64_t>("max-messages");
    int maxMsgs = static_cast<int>(std::clamp<int64_t>(maxRaw, 1, 20));

    for (auto const& message : f.newMessages) {
        // An incoming message newer than its ban event means the user is
        // allowed to post again. This also clears stale mute state for users
        // unmuted by a moderator or Nightbot.
        auto isStillBanned = [&](auto& bannedUsers, std::string const& key) {
            if (key.empty()) return false;
            auto it = bannedUsers.find(key);
            if (it == bannedUsers.end()) return false;
            if (message.publishedAt.empty() || it->second.empty() || message.publishedAt >= it->second) {
                bannedUsers.erase(it);
                return false;
            }
            return true;
        };
        bool bannedByChannel = isStillBanned(m_bannedChannelIds, message.channelId);
        bool bannedByName = isStillBanned(m_bannedUserNames, message.author);
        if (bannedByChannel || bannedByName) {
            continue;
        }

        // Prevent duplicate or previously seen messages from ever re-appearing
        if (!message.id.empty()) {
            if (m_seenMessageIds.count(message.id)) continue;
            m_seenMessageIds.insert(message.id);
        }

        std::vector<CCLabelBMFont*> fadeLabels;
        std::vector<LevelLabelEntry> levelLabels;
        auto* rowNode = this->buildMessageRow(message, fadeLabels, levelLabels);
        m_content->addChild(rowNode);
        RowEntry row;
        row.node = rowNode;
        row.messageId = message.id;
        row.author = message.author;
        row.channelId = message.channelId;
        row.text = message.text;
        row.fadeLabels = std::move(fadeLabels);
        row.levelLabels = std::move(levelLabels);
        row.isNew = true;
        m_rows.push_back(std::move(row));
        changed = true;
    }

    // 4. Enforce max-messages (oldest at top are removed first)
    while (static_cast<int>(m_rows.size()) > maxMsgs) {
        auto oldest = std::move(m_rows.front());
        m_rows.erase(m_rows.begin());
        if (oldest.isNew) {
            oldest.node->removeFromParentAndCleanup(true);
        } else {
            rowsToAnimateOut.push_back(std::move(oldest));
        }
        changed = true;
    }

    if (changed) {
        m_animateRowsOnRelayout = !rowsToAnimateOut.empty();
        this->applyPosition();
    }

    for (auto& row : rowsToAnimateOut) {
        if (!row.node || !row.node->getParent()) continue;
        float exitDistance = row.node->getContentSize().height + kRowGap;
        auto* moveAndRemove = CCSequence::create(
            CCEaseSineOut::create(CCMoveBy::create(kScrollDuration, ccp(0.0f, exitDistance))),
            CCCallFuncN::create(this, callfuncN_selector(LiveyChatOverlay::removeAnimatedRow)),
            nullptr);
        row.node->runAction(moveAndRemove);
        for (auto* label : row.fadeLabels) {
            if (label) label->runAction(CCFadeOut::create(kScrollDuration));
        }
    }

    this->startNextLevelRequest();
}

CCNode* LiveyChatOverlay::buildMessageRow(
    ChatMessage const& message,
    std::vector<CCLabelBMFont*>& fadeLabels,
    std::vector<LevelLabelEntry>& levelLabels) {
    struct LineItem {
        CCNode* node = nullptr;
        bool isMenuItem = false;
        float x = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
    };

    struct RowLine {
        std::vector<LineItem> items;
        float width = 0.0f;
    };

    std::vector<RowLine> lines;
    RowLine currentLine;
    float curX = 0.0f;

    // 1. Author (colored according to username, Streamlabs Clean style: no colon)
    float authorW = 0.0f, authorH = 0.0f;
    ccColor3B authorColor = getAuthorColor(message.author);
    auto* authorNode = createShadowedLabel(
        message.author, "chatFont.fnt", 0.5f, authorColor, &authorW, &authorH, false,
        &fadeLabels
    );
    currentLine.items.push_back(LineItem{ authorNode, false, curX, authorW, authorH });
    curX += authorW + kWordGap;
    currentLine.width = curX;

    // 2. Message tokens (clean white text, clickable green level IDs with realistic shadow)
    for (auto const& tok : tokenizeMessage(message.text)) {
        if (tok.type == ChatTokenType::Newline) {
            lines.push_back(std::move(currentLine));
            currentLine = RowLine{};
            curX = 0.0f;
            continue;
        }

        if (tok.type == ChatTokenType::LevelID) {
            int levelID = 0;
            try { levelID = std::stoi(tok.text); } catch (...) {}
            auto* item = this->buildIdItem(levelID, fadeLabels, levelLabels);
            float w = item->getContentSize().width;
            float h = item->getContentSize().height;
            if (curX > 0.0f && curX + w > kTextWrapWidth) {
                lines.push_back(std::move(currentLine));
                currentLine = RowLine{};
                curX = 0.0f;
            }
            currentLine.items.push_back(LineItem{ item, true, curX, w, h });
            curX += w + kWordGap;
            currentLine.width = curX;
        } else {
            float w = 0.0f, h = 0.0f;
            auto* wordNode = createShadowedLabel(
                tok.text, "chatFont.fnt", 0.5f, ccc3(255, 255, 255), &w, &h, false,
                &fadeLabels
            );
            if (curX > 0.0f && curX + w > kTextWrapWidth) {
                lines.push_back(std::move(currentLine));
                currentLine = RowLine{};
                curX = 0.0f;
            }
            currentLine.items.push_back(LineItem{ wordNode, false, curX, w, h });
            curX += w + kWordGap;
            currentLine.width = curX;
        }
    }

    if (!currentLine.items.empty()) {
        lines.push_back(std::move(currentLine));
    }

    if (lines.empty()) {
        lines.push_back(RowLine{});
    }

    size_t numLines = lines.size();
    float rowH = static_cast<float>(numLines) * kLineHeight;
    float maxExtent = 0.0f;
    for (auto const& l : lines) {
        maxExtent = std::max(maxExtent, l.width);
    }
    float rowW = std::min(maxExtent, kTextWrapWidth);

    auto* row = CCNode::create();
    row->ignoreAnchorPointForPosition(false);
    row->setAnchorPoint(ccp(0.0f, 0.0f));
    row->setContentSize(CCSize(rowW, rowH));

    auto* menu = CCMenu::create();
    menu->ignoreAnchorPointForPosition(false);
    menu->setAnchorPoint(ccp(0.0f, 0.0f));
    menu->setPosition(ccp(0.0f, 0.0f));
    menu->setContentSize(CCSize(rowW, rowH));
    row->addChild(menu);

    for (size_t lineIdx = 0; lineIdx < numLines; ++lineIdx) {
        // lineIdx 0 is top line; lineIdx (numLines - 1) is bottom line
        float lineBottom = rowH - static_cast<float>(lineIdx + 1) * kLineHeight;
        for (auto const& item : lines[lineIdx].items) {
            if (item.isMenuItem) {
                item.node->setPosition(ccp(item.x + item.width / 2.0f, lineBottom + item.height / 2.0f));
                menu->addChild(item.node);
            } else {
                item.node->setPosition(ccp(item.x, lineBottom));
                row->addChild(item.node);
            }
        }
    }

    return row;
}

CCMenuItemSpriteExtra* LiveyChatOverlay::buildIdItem(
    int levelID,
    std::vector<CCLabelBMFont*>& fadeLabels,
    std::vector<LevelLabelEntry>& levelLabels) {
    float w = 0.0f, h = 0.0f;
    CCLabelBMFont* baseLabel = nullptr;
    ccColor3B color = kInvalidLevelColor;
    std::string labelText = std::to_string(levelID);
    if (auto it = m_levelIdValid.find(levelID); it != m_levelIdValid.end() && it->second) {
        color = kValidLevelColor;
        if (auto name = m_levelIdNames.find(levelID);
            name != m_levelIdNames.end() && !name->second.empty()) {
            labelText = name->second;
        }
    }

    auto* labelNode = createShadowedLabel(
        labelText, "chatFont.fnt", 0.5f, color, &w, &h, true,
        &fadeLabels, &baseLabel
    );
    levelLabels.push_back(LevelLabelEntry{ levelID, baseLabel });
    this->queueLevelValidation(levelID);

    auto* item = CCMenuItemSpriteExtra::create(
        labelNode, this, menu_selector(LiveyChatOverlay::onLevelIDClicked));
    item->setTag(levelID);
    item->setContentSize(CCSize(w, h));
    return item;
}

void LiveyChatOverlay::relayout() {
    bool titleVisible  = m_title  && m_title->isVisible();
    bool statusVisible = m_status && m_status->isVisible();
    bool hasHeaders    = titleVisible || statusVisible;

    // When all headers are disabled and there are no messages,
    // collapse completely and hide the background (eliminates awkward empty box)
    if (!hasHeaders && m_rows.empty()) {
        this->setContentSize(CCSize(0.0f, 0.0f));
        if (m_bg) {
            m_bg->setVisible(false);
            m_bg->setContentSize(CCSize(0.0f, 0.0f));
        }
        m_animateRowsOnRelayout = false;
        return;
    }

    if (m_bg) {
        m_bg->setVisible(true);
    }

    // Streamlabs style: tight, clean vertical padding when headers are hidden
    float padTop    = hasHeaders ? 6.0f : 4.0f;
    float padBottom = hasHeaders ? 6.0f : 4.0f;
    float padLeft   = hasHeaders ? 8.0f : 6.0f;
    float padRight  = hasHeaders ? 8.0f : 6.0f;

    // Compute total content height dynamically based on each row's actual height
    float contentH = 0.0f;
    float maxRowW = 0.0f;
    for (size_t i = 0; i < m_rows.size(); ++i) {
        float rh = m_rows[i].node->getContentSize().height;
        float rw = m_rows[i].node->getContentSize().width;
        contentH += rh;
        if (i + 1 < m_rows.size()) {
            contentH += kRowGap;
        }
        maxRowW = std::max(maxRowW, rw);
    }

    // Stack rows from top to bottom:
    // m_rows[0] is oldest (at the top)
    // m_rows.back() is newest (at the bottom)
    float curY = contentH;
    for (auto& entry : m_rows) {
        float rh = entry.node->getContentSize().height;
        curY -= rh;
        CCPoint target = ccp(padLeft, curY);
        if (m_animateRowsOnRelayout && !entry.isNew) {
            entry.node->stopAllActions();
            entry.node->runAction(CCEaseSineOut::create(
                CCMoveTo::create(kScrollDuration, target)));
        } else {
            entry.node->setPosition(target);
        }
        entry.isNew = false;
        curY -= kRowGap;
    }
    m_animateRowsOnRelayout = false;

    float titleH  = titleVisible  ? m_title->getContentSize().height  * m_title->getScaleY()  : 0.0f;
    float titleW  = titleVisible  ? m_title->getContentSize().width   * m_title->getScaleX()  : 0.0f;
    float statusH = statusVisible ? m_status->getContentSize().height * m_status->getScaleY() : 0.0f;
    float statusW = statusVisible ? m_status->getContentSize().width  * m_status->getScaleX() : 0.0f;

    float minW = hasHeaders ? kMinPanelWidth : (m_rows.empty() ? 0.0f : 40.0f);
    float panelW = std::clamp(
        std::max({ maxRowW, titleW, statusW }) + padLeft + padRight,
        minW, kMaxPanelWidth);

    float headerH = 0.0f;
    if (titleVisible)  headerH += titleH;
    if (titleVisible && statusVisible) headerH += 2.0f;
    if (statusVisible) headerH += statusH;
    if (hasHeaders && !m_rows.empty()) headerH += 4.0f;

    float totalH = padTop + headerH + contentH + padBottom;

    this->setContentSize(CCSize(panelW, totalH));
    if (m_bg)
        m_bg->setContentSize(CCSize(panelW, totalH));

    // Position header elements from the top down.
    float top = totalH - padTop;
    if (titleVisible) {
        m_title->setPosition(ccp(padLeft, top));
        top -= titleH;
        if (statusVisible) top -= 2.0f;
    }
    if (statusVisible) {
        m_status->setPosition(ccp(padLeft, top));
        top -= statusH;
    }
    if (hasHeaders && !m_rows.empty()) {
        top -= 4.0f;
    }
    if (m_content) {
        m_content->setContentSize(CCSize(panelW, contentH));
        m_content->setPosition(ccp(0.0f, top - contentH));
    }
}

void LiveyChatOverlay::setStatus(std::string const& status) {
    if (m_status) {
        m_status->setString(status.c_str());
        if (m_status->isVisible()) {
            this->applyPosition();
        }
    }
}

// --- Callbacks -------------------------------------------------------------

void LiveyChatOverlay::onLevelIDClicked(CCObject* sender) {
    int levelID = sender->getTag();
    this->openLevel(levelID);
}

void LiveyChatOverlay::queueLevelValidation(int levelID) {
    if (m_levelIdValid.contains(levelID)) return;
    if (!m_queuedLevelValidations.insert(levelID).second) return;
    m_levelRequestQueue.push_back(LevelRequest{ levelID, false, 0 });
}

void LiveyChatOverlay::setLevelValidation(int levelID, bool valid) {
    m_levelIdValid[levelID] = valid;
    m_queuedLevelValidations.erase(levelID);
    m_levelRequestQueue.erase(
        std::remove_if(m_levelRequestQueue.begin(), m_levelRequestQueue.end(), [&](LevelRequest const& request) {
            return request.levelID == levelID && !request.openLevelWhenLoaded;
        }),
        m_levelRequestQueue.end());

    ccColor3B color = valid ? kValidLevelColor : kInvalidLevelColor;
    for (auto const& row : m_rows) {
        for (auto const& entry : row.levelLabels) {
            if (entry.levelID == levelID && entry.label)
                entry.label->setColor(color);
        }
    }
}

void LiveyChatOverlay::setLevelName(int levelID, std::string const& name) {
    if (name.empty()) return;
    m_levelIdNames[levelID] = name;
    bool rowsChanged = false;

    for (auto& row : m_rows) {
        bool containsLevel = std::any_of(
            row.levelLabels.begin(), row.levelLabels.end(),
            [&](LevelLabelEntry const& entry) { return entry.levelID == levelID; });
        if (!containsLevel || !row.node) continue;

        ChatMessage message;
        message.id = row.messageId;
        message.author = row.author;
        message.channelId = row.channelId;
        message.text = row.text;

        std::vector<CCLabelBMFont*> fadeLabels;
        std::vector<LevelLabelEntry> levelLabels;
        auto* replacement = this->buildMessageRow(message, fadeLabels, levelLabels);
        replacement->setPosition(row.node->getPosition());
        m_content->addChild(replacement, row.node->getZOrder());
        row.node->removeFromParentAndCleanup(true);

        row.node = replacement;
        row.fadeLabels = std::move(fadeLabels);
        row.levelLabels = std::move(levelLabels);
        rowsChanged = true;
    }

    if (rowsChanged)
        this->applyPosition();
}

void LiveyChatOverlay::startNextLevelRequest() {
    if (m_activeLevelRequest || m_levelRequestQueue.empty()) return;

    m_activeLevelRequest = m_levelRequestQueue.front();
    m_levelRequestQueue.pop_front();

    auto glm = GameLevelManager::sharedState();
    m_prevManagerDelegate = glm->m_levelManagerDelegate;
    glm->m_levelManagerDelegate = this;
    this->requestLevel(m_activeLevelRequest->levelID);
}

void LiveyChatOverlay::finishLevelRequest() {
    this->restoreLevelManagerDelegate();
    m_activeLevelRequestKey.clear();
    m_activeLevelRequest.reset();
    this->startNextLevelRequest();
}

void LiveyChatOverlay::openLevel(int levelID) {
    // Put user clicks ahead of background validation requests.
    m_levelRequestQueue.push_front(LevelRequest{ levelID, true, 0 });
    this->startNextLevelRequest();
}

void LiveyChatOverlay::requestLevel(int levelID) {
    auto glm = GameLevelManager::sharedState();
    std::string query = std::to_string(levelID);
    auto search = GJSearchObject::create(SearchType::Type19, query);
    auto key = search->getKey();
    m_activeLevelRequestKey = key ? key : "";
    glm->getOnlineLevels(search);
}

void LiveyChatOverlay::restoreLevelManagerDelegate() {
    auto glm = GameLevelManager::sharedState();
    if (glm->m_levelManagerDelegate == this)
        glm->m_levelManagerDelegate = m_prevManagerDelegate;
    m_prevManagerDelegate = nullptr;
}

void LiveyChatOverlay::handleLevelsLoaded(cocos2d::CCArray* levels, char const* key) {
    if (!m_activeLevelRequest || !key || m_activeLevelRequestKey != key) return;

    GJGameLevel* requestedLevel = nullptr;
    if (levels) {
        for (unsigned int i = 0; i < levels->count(); ++i) {
            auto* level = static_cast<GJGameLevel*>(levels->objectAtIndex(i));
            if (level && level->m_levelID.value() == m_activeLevelRequest->levelID) {
                requestedLevel = level;
                break;
            }
        }
    }

    if (requestedLevel) {
        this->setLevelValidation(m_activeLevelRequest->levelID, true);
        this->setLevelName(
            m_activeLevelRequest->levelID,
            requestedLevel->m_levelName.c_str());
        if (m_activeLevelRequest->openLevelWhenLoaded) {
            auto* scene = LevelInfoLayer::scene(requestedLevel, false);
            CCDirector::sharedDirector()->pushScene(scene);
        }
    } else {
        if (m_activeLevelRequest->openLevelWhenLoaded)
            log::warn("LiveyChat: level {} was not found", m_activeLevelRequest->levelID);
        this->setLevelValidation(m_activeLevelRequest->levelID, false);
    }
    this->finishLevelRequest();
}

void LiveyChatOverlay::loadLevelsFinished(cocos2d::CCArray* levels, char const* key) {
    if (!m_activeLevelRequest || !key || m_activeLevelRequestKey != key) {
        if (m_prevManagerDelegate)
            m_prevManagerDelegate->loadLevelsFinished(levels, key);
        return;
    }
    this->handleLevelsLoaded(levels, key);
}

void LiveyChatOverlay::loadLevelsFailed(char const* key) {
    if (!m_activeLevelRequest || !key || m_activeLevelRequestKey != key) {
        if (m_prevManagerDelegate)
            m_prevManagerDelegate->loadLevelsFailed(key);
        return;
    }
    this->handleLevelsFailed(key);
}

void LiveyChatOverlay::loadLevelsFinished(cocos2d::CCArray* levels, char const* key, int type) {
    if (!m_activeLevelRequest || !key || m_activeLevelRequestKey != key) {
        if (m_prevManagerDelegate)
            m_prevManagerDelegate->loadLevelsFinished(levels, key, type);
        return;
    }
    this->handleLevelsLoaded(levels, key);
}

void LiveyChatOverlay::loadLevelsFailed(char const* key, int type) {
    if (!m_activeLevelRequest || !key || m_activeLevelRequestKey != key) {
        if (m_prevManagerDelegate)
            m_prevManagerDelegate->loadLevelsFailed(key, type);
        return;
    }
    this->handleLevelsFailed(key);
}

void LiveyChatOverlay::handleLevelsFailed(char const* key) {
    if (!m_activeLevelRequest || !key || m_activeLevelRequestKey != key) return;

    if (m_activeLevelRequest->networkRetries == 0) {
        auto retry = *m_activeLevelRequest;
        ++retry.networkRetries;
        m_levelRequestQueue.push_front(retry);
        this->finishLevelRequest();
        return;
    }

    int levelID = m_activeLevelRequest->levelID;
    if (m_activeLevelRequest->openLevelWhenLoaded)
        log::warn("LiveyChat: failed to load level {}", levelID);
    // A transport/server failure does not mean the level ID is invalid.
    // Leave it uncached so a later mention can retry the lookup.
    m_queuedLevelValidations.erase(levelID);
    this->finishLevelRequest();
}

void LiveyChatOverlay::removeAnimatedRow(CCNode* node) {
    if (node && node->getParent() == m_content)
        node->removeFromParentAndCleanup(true);
}

// ---------------------------------------------------------------------------
// Mod entry point
// ---------------------------------------------------------------------------

$on_mod(Loaded) {
    auto* overlay = LiveyChatOverlay::create();
    OverlayManager::get()->addChild(overlay);

    overlay->applyEnabled(Mod::get()->getSettingValue<bool>("enabled"));

    // React to setting changes without restarting the game.
    listenForSettingChanges<bool>("enabled", [](bool v) {
        if (auto* o = LiveyChatOverlay::get()) o->applyEnabled(v);
    });
    listenForSettingChanges<std::string>("position", [](std::string const&) {
        if (auto* o = LiveyChatOverlay::get()) o->applyPosition();
    });
    listenForSettingChanges<double>("opacity", [](double) {
        if (auto* o = LiveyChatOverlay::get()) o->applyOpacity();
    });
    listenForSettingChanges<int64_t>("max-messages", [](int64_t) {
        if (auto* o = LiveyChatOverlay::get()) o->applyPosition();
    });
    listenForSettingChanges<bool>("show-title", [](bool) {
        if (auto* o = LiveyChatOverlay::get()) o->applyVisibilityFlags();
    });
    listenForSettingChanges<bool>("show-status", [](bool) {
        if (auto* o = LiveyChatOverlay::get()) o->applyVisibilityFlags();
    });

    // Network-related settings: restart the polling loop so they take effect.
    listenForSettingChanges<std::string>("video-id", [](std::string const&) {
        if (auto* o = LiveyChatOverlay::get()) o->restartPolling();
    });
    listenForSettingChanges<std::string>("chat-id", [](std::string const&) {
        if (auto* o = LiveyChatOverlay::get()) o->restartPolling();
    });
    listenForSettingChanges<std::string>("api-key", [](std::string const&) {
        if (auto* o = LiveyChatOverlay::get()) o->restartPolling();
    });
    listenForSettingChanges<std::string>("provider", [](std::string const&) {
        if (auto* o = LiveyChatOverlay::get()) o->restartPolling();
    });
    listenForSettingChanges<std::string>("twitch-channel", [](std::string const&) {
        if (auto* o = LiveyChatOverlay::get()) o->restartPolling();
    });
    listenForSettingChanges<std::string>("twitch-username", [](std::string const&) {
        if (auto* o = LiveyChatOverlay::get()) o->restartPolling();
    });
    listenForSettingChanges<std::string>("twitch-oauth-token", [](std::string const&) {
        if (auto* o = LiveyChatOverlay::get()) o->restartPolling();
    });
    listenForSettingChanges<std::string>("kick-channel", [](std::string const&) {
        if (auto* o = LiveyChatOverlay::get()) o->restartPolling();
    });
}
