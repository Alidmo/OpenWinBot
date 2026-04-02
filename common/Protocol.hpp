#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// Protocol.hpp — shared data model for the OpenWinBot ZeroMQ protocol.
//
// Wire formats (all JSON, published/received over ZMQ):
//
//   Full state  (observer → subscribers, always first message):
//     { "type":"full", "timestamp":…, "window":"…", "elements":[…] }
//
//   Delta state (observer → subscribers, when --delta is active):
//     { "type":"delta", "timestamp":…, "window":"…",
//       "added":[…], "removed":["id1","id2"], "changed":[…] }
//
//   Action command (client → actuator):
//     { "action":"click",    "x":125, "y":225 }
//     { "action":"type",     "text":"Hello" }
//     { "action":"click_id", "id":"0a1b2c3d4e5f6789" }
//
//   Action response (actuator → client):
//     { "status":"ok",    "message":"" }
//     { "status":"error", "message":"element id not found" }
// ─────────────────────────────────────────────────────────────────────────────

#include <cstdint>
#include <functional>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace winbot {

// ── Rect ──────────────────────────────────────────────────────────────────────

struct Rect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    [[nodiscard]] int cx() const noexcept { return x + w / 2; }
    [[nodiscard]] int cy() const noexcept { return y + h / 2; }

    bool operator==(const Rect& o) const noexcept {
        return x == o.x && y == o.y && w == o.w && h == o.h;
    }
    bool operator!=(const Rect& o) const noexcept { return !(*this == o); }
};

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Rect, x, y, w, h)

// ── UiElement ─────────────────────────────────────────────────────────────────

struct UiElement {
    std::string id;         ///< Stable hex hash: type+name+rect
    std::string type;       ///< "Button", "Text", "Edit", …
    std::string name;       ///< Accessible name (UIA Name or AutomationId)
    Rect        rect;       ///< Screen-coordinate bounding box
    std::string role;       ///< "actionable" | "informational" | ""
    bool        is_enabled = true; ///< False when greyed-out

    bool operator==(const UiElement& o) const noexcept {
        return id == o.id && name == o.name && rect == o.rect
            && role == o.role && is_enabled == o.is_enabled;
    }
    bool operator!=(const UiElement& o) const noexcept { return !(*this == o); }
};

inline void to_json(nlohmann::json& j, const UiElement& e) {
    j = {{"id", e.id}, {"type", e.type}, {"name", e.name},
         {"rect", e.rect}, {"role", e.role}, {"is_enabled", e.is_enabled}};
}

inline void from_json(const nlohmann::json& j, UiElement& e) {
    j.at("id").get_to(e.id);
    j.at("type").get_to(e.type);
    j.at("name").get_to(e.name);
    j.at("rect").get_to(e.rect);
    e.role       = j.value("role",       std::string{});
    e.is_enabled = j.value("is_enabled", true);
}

// ── StateMessage ──────────────────────────────────────────────────────────────

/// Full state snapshot published by win-observer. type is always "full".
struct StateMessage {
    std::string          type      = "full"; ///< Discriminator — always "full"
    int64_t              timestamp = 0;
    std::string          window;
    std::vector<UiElement> elements;
};

inline void to_json(nlohmann::json& j, const StateMessage& s) {
    j = {{"type", s.type}, {"timestamp", s.timestamp},
         {"window", s.window}, {"elements", s.elements}};
}

inline void from_json(const nlohmann::json& j, StateMessage& s) {
    s.type      = j.value("type", std::string{"full"});
    j.at("timestamp").get_to(s.timestamp);
    j.at("window").get_to(s.window);
    j.at("elements").get_to(s.elements);
}

// ── DeltaMessage ──────────────────────────────────────────────────────────────

/// Incremental update published by win-observer when --delta is active.
/// type is always "delta". Subscribers must have received at least one
/// StateMessage ("full") before applying deltas.
struct DeltaMessage {
    std::string              type      = "delta"; ///< Discriminator — always "delta"
    int64_t                  timestamp = 0;
    std::string              window;
    std::vector<UiElement>   added;
    std::vector<std::string> removed;  ///< IDs of elements that disappeared
    std::vector<UiElement>   changed;  ///< Elements whose properties changed
};

inline void to_json(nlohmann::json& j, const DeltaMessage& d) {
    j = {{"type", d.type}, {"timestamp", d.timestamp}, {"window", d.window},
         {"added", d.added}, {"removed", d.removed}, {"changed", d.changed}};
}

inline void from_json(const nlohmann::json& j, DeltaMessage& d) {
    d.type      = j.value("type", std::string{"delta"});
    j.at("timestamp").get_to(d.timestamp);
    j.at("window").get_to(d.window);
    j.at("added").get_to(d.added);
    j.at("removed").get_to(d.removed);
    j.at("changed").get_to(d.changed);
}

// ── ActionCommand ─────────────────────────────────────────────────────────────

struct ActionCommand {
    std::string action; ///< "click" | "type" | "click_id"
    int         x    = 0;
    int         y    = 0;
    std::string text;   ///< For "type"
    std::string id;     ///< For "click_id" — element id from StateMessage
};

inline void to_json(nlohmann::json& j, const ActionCommand& a) {
    j["action"] = a.action;
    if      (a.action == "click")    { j["x"] = a.x; j["y"] = a.y; }
    else if (a.action == "type")     { j["text"] = a.text; }
    else if (a.action == "click_id") { j["id"] = a.id; }
}

inline void from_json(const nlohmann::json& j, ActionCommand& a) {
    j.at("action").get_to(a.action);
    if (a.action == "click") {
        if (j.contains("x")) j.at("x").get_to(a.x);
        if (j.contains("y")) j.at("y").get_to(a.y);
    } else if (a.action == "type") {
        if (j.contains("text")) j.at("text").get_to(a.text);
    } else if (a.action == "click_id") {
        if (j.contains("id")) j.at("id").get_to(a.id);
    }
}

// ── ActionResponse ────────────────────────────────────────────────────────────

struct ActionResponse {
    std::string status;  ///< "ok" | "error"
    std::string message; ///< Empty on success
};

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ActionResponse, status, message)

// ── Helpers ───────────────────────────────────────────────────────────────────

/// Stable 16-char hex ID for a UI element (boost-style hash_combine).
inline std::string make_element_id(const std::string& type,
                                   const std::string& name,
                                   const Rect& r) {
    std::size_t seed = 0;
    auto combine = [&seed](std::size_t v) noexcept {
        seed ^= v + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
    };
    combine(std::hash<std::string>{}(type));
    combine(std::hash<std::string>{}(name));
    combine(std::hash<int>{}(r.x));
    combine(std::hash<int>{}(r.y));
    combine(std::hash<int>{}(r.w));
    combine(std::hash<int>{}(r.h));
    std::ostringstream ss;
    ss << std::hex << std::setw(16) << std::setfill('0') << seed;
    return ss.str();
}

} // namespace winbot
