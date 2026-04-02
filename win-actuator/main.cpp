// win-actuator — receives JSON action commands over a ZeroMQ REP socket and
// injects simulated input into the target window via SendInput.
//
// CLI: win-actuator.exe --window "Calculator" [--bind tcp://*:5556]
//                       [--obs tcp://localhost:5555]
//
// --obs <addr>
//   When provided, a background thread subscribes to the observer's PUB socket
//   and maintains a local cache of the last known StateMessage (handling both
//   "full" and "delta" message types). This enables the "click_id" action:
//   the client sends {"action":"click_id","id":"…"} and the actuator resolves
//   the element's centre from the cache automatically — no coordinate math needed.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <zmq.hpp>
#include "Protocol.hpp"

// ── Signal handling ───────────────────────────────────────────────────────────

static std::atomic<bool> g_running{true};
static void on_signal(int) noexcept { g_running = false; }

// ── String helpers ────────────────────────────────────────────────────────────

static std::wstring utf8_to_wide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring w(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, w.data(), n);
    return w;
}

// ── Window finder ─────────────────────────────────────────────────────────────

struct FindData { std::wstring fragment; HWND result = nullptr; };

static BOOL CALLBACK enum_windows_proc(HWND hwnd, LPARAM lp) noexcept {
    if (!IsWindowVisible(hwnd)) return TRUE;
    wchar_t buf[512] = {};
    GetWindowTextW(hwnd, buf, 512);
    auto* d = reinterpret_cast<FindData*>(lp);
    if (std::wstring(buf).find(d->fragment) != std::wstring::npos) {
        d->result = hwnd; return FALSE;
    }
    return TRUE;
}

static HWND find_target_hwnd(const std::wstring& frag) {
    FindData d{frag, nullptr};
    EnumWindows(enum_windows_proc, reinterpret_cast<LPARAM>(&d));
    return d.result;
}

// ── State cache (populated by background sync thread) ─────────────────────────

static std::mutex              g_state_mutex;
static winbot::StateMessage    g_cached_state;
static bool                    g_has_state = false;

// Apply an incremental delta onto the cached full state.
static void apply_delta(const winbot::DeltaMessage& delta) {
    // Remove
    for (const auto& id : delta.removed) {
        auto it = std::find_if(g_cached_state.elements.begin(),
                               g_cached_state.elements.end(),
                               [&](const winbot::UiElement& e){ return e.id == id; });
        if (it != g_cached_state.elements.end())
            g_cached_state.elements.erase(it);
    }
    // Update changed
    for (const auto& ce : delta.changed) {
        auto it = std::find_if(g_cached_state.elements.begin(),
                               g_cached_state.elements.end(),
                               [&](const winbot::UiElement& e){ return e.id == ce.id; });
        if (it != g_cached_state.elements.end()) *it = ce;
    }
    // Append added
    for (const auto& ae : delta.added)
        g_cached_state.elements.push_back(ae);

    g_cached_state.timestamp = delta.timestamp;
}

// Background thread: subscribes to the observer PUB socket and keeps
// g_cached_state up to date. Handles both "full" and "delta" messages.
static void state_sync_thread(const std::string& obs_addr) {
    zmq::context_t ctx{1};
    zmq::socket_t  sub{ctx, zmq::socket_type::sub};
    sub.set(zmq::sockopt::rcvtimeo, 200);
    sub.set(zmq::sockopt::subscribe, "");
    sub.connect(obs_addr);

    std::cout << "[win-actuator] State sync connected to " << obs_addr << "\n";

    while (g_running) {
        zmq::message_t msg;
        if (!sub.recv(msg)) continue; // timeout — check g_running

        try {
            const std::string payload(static_cast<char*>(msg.data()), msg.size());
            const auto        j    = nlohmann::json::parse(payload);
            const std::string type = j.value("type", "full");

            std::lock_guard<std::mutex> lock(g_state_mutex);

            if (type == "full") {
                g_cached_state = j.get<winbot::StateMessage>();
                g_has_state    = true;
            } else if (type == "delta" && g_has_state) {
                apply_delta(j.get<winbot::DeltaMessage>());
            }
        } catch (const std::exception& e) {
            std::cerr << "[win-actuator] sync parse error: " << e.what() << "\n";
        }
    }

    sub.close();
    ctx.close();
}

// ── Input injection ───────────────────────────────────────────────────────────

static winbot::ActionResponse inject_click(HWND hwnd, int x, int y) {
    if (!hwnd || !IsWindow(hwnd))
        return {"error", "target window not found"};

    SetForegroundWindow(hwnd);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const int sw = GetSystemMetrics(SM_CXSCREEN);
    const int sh = GetSystemMetrics(SM_CYSCREEN);
    if (!sw || !sh) return {"error", "GetSystemMetrics returned 0"};

    const LONG nx = MulDiv(x, 65535, sw);
    const LONG ny = MulDiv(y, 65535, sh);

    INPUT inputs[3] = {};
    inputs[0].type = INPUT_MOUSE; inputs[0].mi.dx = nx; inputs[0].mi.dy = ny;
    inputs[0].mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE;
    inputs[1].type = INPUT_MOUSE; inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    inputs[2].type = INPUT_MOUSE; inputs[2].mi.dwFlags = MOUSEEVENTF_LEFTUP;

    if (SendInput(3, inputs, sizeof(INPUT)) != 3)
        return {"error", "SendInput failed — UIPI block?"};

    return {"ok", ""};
}

static winbot::ActionResponse inject_text(HWND hwnd, const std::string& utf8) {
    if (!hwnd || !IsWindow(hwnd))
        return {"error", "target window not found"};

    SetForegroundWindow(hwnd);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const std::wstring wtext = utf8_to_wide(utf8);
    if (wtext.empty()) return {"ok", ""};

    std::vector<INPUT> inputs;
    inputs.reserve(wtext.size() * 2);
    for (wchar_t ch : wtext) {
        INPUT dn{}, up{};
        dn.type = INPUT_KEYBOARD; dn.ki.wScan = ch; dn.ki.dwFlags = KEYEVENTF_UNICODE;
        up = dn; up.ki.dwFlags |= KEYEVENTF_KEYUP;
        inputs.push_back(dn); inputs.push_back(up);
    }

    const UINT exp  = static_cast<UINT>(inputs.size());
    const UINT sent = SendInput(exp, inputs.data(), sizeof(INPUT));
    if (sent != exp) return {"error", "SendInput partial failure — UIPI block?"};

    return {"ok", ""};
}

// ── Action dispatcher ─────────────────────────────────────────────────────────

static winbot::ActionResponse dispatch(const winbot::ActionCommand& cmd,
                                        const std::wstring& window_wide) {
    HWND hwnd = find_target_hwnd(window_wide);

    // ── click ─────────────────────────────────────────────────────────────────
    if (cmd.action == "click") {
        std::cout << "[win-actuator] click (" << cmd.x << ", " << cmd.y << ")\n";
        return inject_click(hwnd, cmd.x, cmd.y);

    // ── type ──────────────────────────────────────────────────────────────────
    } else if (cmd.action == "type") {
        std::cout << "[win-actuator] type \"" << cmd.text << "\"\n";
        return inject_text(hwnd, cmd.text);

    // ── click_id ──────────────────────────────────────────────────────────────
    // Resolves element centre from the locally cached state — no coordinates
    // required from the caller. Requires --obs to be set so the cache is live.
    } else if (cmd.action == "click_id") {
        std::lock_guard<std::mutex> lock(g_state_mutex);

        if (!g_has_state)
            return {"error", "no state cached yet — is --obs set and win-observer running?"};

        const auto& elems = g_cached_state.elements;
        auto it = std::find_if(elems.begin(), elems.end(),
                               [&](const winbot::UiElement& e){ return e.id == cmd.id; });

        if (it == elems.end())
            return {"error", "element id not found in cached state: " + cmd.id};

        if (!it->is_enabled)
            return {"error", "element is disabled: " + it->name};

        const int cx = it->rect.cx();
        const int cy = it->rect.cy();
        std::cout << "[win-actuator] click_id " << cmd.id.substr(0, 8)
                  << " → \"" << it->name << "\" (" << cx << ", " << cy << ")\n";
        return inject_click(hwnd, cx, cy);

    } else {
        std::cerr << "[win-actuator] unknown action: " << cmd.action << "\n";
        return {"error", "unknown action: " + cmd.action};
    }
}

// ── CLI parsing ───────────────────────────────────────────────────────────────

struct Config {
    std::string window;
    std::string bind = "tcp://*:5556";
    std::string obs;           // if set, enables state sync + click_id
};

static Config parse_args(int argc, char* argv[]) {
    Config cfg;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if      ((a == "--window" || a == "-w") && i + 1 < argc) cfg.window = argv[++i];
        else if ((a == "--bind"   || a == "-b") && i + 1 < argc) cfg.bind   = argv[++i];
        else if ((a == "--obs"    || a == "-o") && i + 1 < argc) cfg.obs    = argv[++i];
    }
    return cfg;
}

// ── Entry point ───────────────────────────────────────────────────────────────

int main(int argc, char* argv[]) {
    const auto cfg = parse_args(argc, argv);

    if (cfg.window.empty()) {
        std::cerr << "Usage: win-actuator --window <title> "
                     "[--bind tcp://*:5556] [--obs tcp://localhost:5555]\n";
        return 1;
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    const std::wstring window_wide = utf8_to_wide(cfg.window);

    std::cout << "[win-actuator] Window  : " << cfg.window << "\n"
              << "[win-actuator] Bind    : " << cfg.bind   << "\n"
              << "[win-actuator] Obs     : " << (cfg.obs.empty() ? "(none — click_id disabled)" : cfg.obs) << "\n";

    // ── Optional state sync thread ────────────────────────────────────────────
    std::thread sync_thread;
    if (!cfg.obs.empty())
        sync_thread = std::thread(state_sync_thread, cfg.obs);

    // ── ZMQ REP socket ────────────────────────────────────────────────────────
    zmq::context_t ctx{1};
    zmq::socket_t  rep{ctx, zmq::socket_type::rep};
    rep.set(zmq::sockopt::rcvtimeo, 100);
    rep.bind(cfg.bind);

    std::cout << "[win-actuator] ZMQ REP bound. Waiting for commands...\n";

    // ── Request / reply loop ──────────────────────────────────────────────────
    while (g_running) {
        zmq::message_t msg;
        if (!rep.recv(msg)) continue;

        const std::string payload(static_cast<char*>(msg.data()), msg.size());
        std::cout << "[win-actuator] recv: " << payload << "\n";

        winbot::ActionResponse response;
        try {
            const auto cmd = nlohmann::json::parse(payload).get<winbot::ActionCommand>();
            response = dispatch(cmd, window_wide);
        } catch (const nlohmann::json::exception& e) {
            response = {"error", std::string("JSON: ") + e.what()};
        } catch (const std::exception& e) {
            response = {"error", e.what()};
        }

        const std::string reply = nlohmann::json(response).dump();
        std::cout << "[win-actuator] reply: " << reply << "\n";
        rep.send(zmq::buffer(reply), zmq::send_flags::none);
    }

    // ── Graceful shutdown ─────────────────────────────────────────────────────
    std::cout << "[win-actuator] Shutting down...\n";
    rep.close();
    ctx.close();
    if (sync_thread.joinable()) sync_thread.join();
    std::cout << "[win-actuator] Clean exit.\n";
    return 0;
}
