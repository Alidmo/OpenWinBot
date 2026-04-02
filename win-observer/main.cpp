// win-observer — digitizes a target window via Windows UIAutomation and
// broadcasts its element tree over a ZeroMQ PUB socket at a fixed FPS.
//
// CLI: win-observer.exe --window "Calculator" [--fps 10] [--bind tcp://*:5555]
//                       [--semantic] [--delta]
//
// --semantic : prune structural noise; emit only actionable + informational elements
// --delta    : after the first full frame, publish incremental change-sets only.
//              On a static screen the delta payload is ~50 bytes instead of ~2 KB.
//              Every 30 ticks a full frame is re-broadcast so late-joining
//              subscribers can bootstrap their local state.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wrl/client.h>
#include <UIAutomation.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <zmq.hpp>
#include "Protocol.hpp"

using Microsoft::WRL::ComPtr;

// ── Signal handling ───────────────────────────────────────────────────────────

static std::atomic<bool> g_running{true};
static void on_signal(int) noexcept { g_running = false; }

// ── String helpers ────────────────────────────────────────────────────────────

static std::string wide_to_utf8(const wchar_t* wstr) {
    if (!wstr || !*wstr) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, s.data(), n, nullptr, nullptr);
    return s;
}
static std::string bstr_to_utf8(BSTR b) { return b ? wide_to_utf8(b) : std::string{}; }
static std::wstring utf8_to_wide(const std::string& u) {
    if (u.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, u.c_str(), -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring w(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u.c_str(), -1, w.data(), n);
    return w;
}

// ── Control-type name ─────────────────────────────────────────────────────────

static const char* control_type_name(CONTROLTYPEID id) noexcept {
    switch (id) {
        case UIA_ButtonControlTypeId:       return "Button";
        case UIA_CalendarControlTypeId:     return "Calendar";
        case UIA_CheckBoxControlTypeId:     return "CheckBox";
        case UIA_ComboBoxControlTypeId:     return "ComboBox";
        case UIA_EditControlTypeId:         return "Edit";
        case UIA_HyperlinkControlTypeId:    return "Hyperlink";
        case UIA_ImageControlTypeId:        return "Image";
        case UIA_ListItemControlTypeId:     return "ListItem";
        case UIA_ListControlTypeId:         return "List";
        case UIA_MenuControlTypeId:         return "Menu";
        case UIA_MenuBarControlTypeId:      return "MenuBar";
        case UIA_MenuItemControlTypeId:     return "MenuItem";
        case UIA_ProgressBarControlTypeId:  return "ProgressBar";
        case UIA_RadioButtonControlTypeId:  return "RadioButton";
        case UIA_ScrollBarControlTypeId:    return "ScrollBar";
        case UIA_SliderControlTypeId:       return "Slider";
        case UIA_SpinnerControlTypeId:      return "Spinner";
        case UIA_StatusBarControlTypeId:    return "StatusBar";
        case UIA_TabControlTypeId:          return "Tab";
        case UIA_TabItemControlTypeId:      return "TabItem";
        case UIA_TextControlTypeId:         return "Text";
        case UIA_ToolBarControlTypeId:      return "ToolBar";
        case UIA_ToolTipControlTypeId:      return "ToolTip";
        case UIA_TreeControlTypeId:         return "Tree";
        case UIA_TreeItemControlTypeId:     return "TreeItem";
        case UIA_CustomControlTypeId:       return "Custom";
        case UIA_GroupControlTypeId:        return "Group";
        case UIA_DataGridControlTypeId:     return "DataGrid";
        case UIA_DataItemControlTypeId:     return "DataItem";
        case UIA_DocumentControlTypeId:     return "Document";
        case UIA_SplitButtonControlTypeId:  return "SplitButton";
        case UIA_WindowControlTypeId:       return "Window";
        case UIA_PaneControlTypeId:         return "Pane";
        case UIA_HeaderControlTypeId:       return "Header";
        case UIA_HeaderItemControlTypeId:   return "HeaderItem";
        case UIA_TableControlTypeId:        return "Table";
        case UIA_TitleBarControlTypeId:     return "TitleBar";
        case UIA_SeparatorControlTypeId:    return "Separator";
        default:                            return "Unknown";
    }
}

// ── Semantic role classifier ──────────────────────────────────────────────────

static const char* classify(CONTROLTYPEID id, bool has_name) noexcept {
    switch (id) {
        case UIA_ButtonControlTypeId:
        case UIA_CheckBoxControlTypeId:
        case UIA_RadioButtonControlTypeId:
        case UIA_EditControlTypeId:
        case UIA_ComboBoxControlTypeId:
        case UIA_ListItemControlTypeId:
        case UIA_MenuItemControlTypeId:
        case UIA_HyperlinkControlTypeId:
        case UIA_SliderControlTypeId:
        case UIA_SpinnerControlTypeId:
        case UIA_SplitButtonControlTypeId:
        case UIA_TabItemControlTypeId:
        case UIA_TreeItemControlTypeId:
        case UIA_DataItemControlTypeId:
            return "actionable";
        case UIA_TextControlTypeId:
        case UIA_StatusBarControlTypeId:
        case UIA_ProgressBarControlTypeId:
        case UIA_HeaderItemControlTypeId:
            return "informational";
        case UIA_GroupControlTypeId:
        case UIA_ToolBarControlTypeId:
        case UIA_MenuBarControlTypeId:
        case UIA_MenuControlTypeId:
        case UIA_TabControlTypeId:
        case UIA_ListControlTypeId:
        case UIA_TreeControlTypeId:
        case UIA_TableControlTypeId:
            return has_name ? "informational" : "";
        default:
            return "";
    }
}

// ── Window finder ─────────────────────────────────────────────────────────────

struct FindData { std::wstring fragment; HWND result = nullptr; };

static BOOL CALLBACK enum_windows_proc(HWND hwnd, LPARAM lp) noexcept {
    if (!IsWindowVisible(hwnd)) return TRUE;
    wchar_t buf[512] = {};
    GetWindowTextW(hwnd, buf, 512);
    auto* d = reinterpret_cast<FindData*>(lp);
    if (std::wstring(buf).find(d->fragment) != std::wstring::npos) {
        d->result = hwnd;
        return FALSE;
    }
    return TRUE;
}

static HWND find_target_hwnd(const std::wstring& frag) {
    FindData d{frag, nullptr};
    EnumWindows(enum_windows_proc, reinterpret_cast<LPARAM>(&d));
    return d.result;
}

// ── UIA tree scanner ──────────────────────────────────────────────────────────

static winbot::StateMessage scan_window(IUIAutomation*            pUia,
                                         IUIAutomationCacheRequest* pCacheReq,
                                         const std::string&         window_title,
                                         bool                       semantic) {
    winbot::StateMessage state;
    state.timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch()).count();
    state.window = window_title;

    HWND hwnd = find_target_hwnd(utf8_to_wide(window_title));
    if (!hwnd) {
        std::cerr << "[win-observer] Window not found: \"" << window_title << "\"\n";
        return state;
    }

    ComPtr<IUIAutomationElement> pRoot;
    if (FAILED(pUia->ElementFromHandle(hwnd, &pRoot)) || !pRoot) return state;

    ComPtr<IUIAutomationCondition> pTrue;
    if (FAILED(pUia->CreateTrueCondition(&pTrue))) return state;

    ComPtr<IUIAutomationElementArray> pArr;
    if (FAILED(pRoot->FindAllBuildCache(TreeScope_Subtree, pTrue.Get(), pCacheReq, &pArr)) || !pArr)
        return state;

    int count = 0;
    pArr->get_Length(&count);
    state.elements.reserve(static_cast<size_t>(count));

    for (int i = 0; i < count; ++i) {
        ComPtr<IUIAutomationElement> pElem;
        if (FAILED(pArr->GetElement(i, &pElem)) || !pElem) continue;

        BOOL offscreen = FALSE;
        pElem->get_CachedIsOffscreen(&offscreen);
        if (offscreen) continue;

        tagRECT rc{};
        if (FAILED(pElem->get_CachedBoundingRectangle(&rc))) continue;
        if (rc.right <= rc.left || rc.bottom <= rc.top) continue;

        CONTROLTYPEID ctid = 0;
        pElem->get_CachedControlType(&ctid);

        BSTR bName = nullptr;
        pElem->get_CachedName(&bName);
        std::string name = bstr_to_utf8(bName);
        SysFreeString(bName);

        if (name.empty()) {
            BSTR bAid = nullptr;
            pElem->get_CachedAutomationId(&bAid);
            name = bstr_to_utf8(bAid);
            SysFreeString(bAid);
        }

        const char* role = classify(ctid, !name.empty());
        if (semantic && role[0] == '\0') continue;

        BOOL enabled = TRUE;
        pElem->get_CachedIsEnabled(&enabled);

        const char* typeName = control_type_name(ctid);
        winbot::Rect r{rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top};

        state.elements.push_back({
            winbot::make_element_id(typeName, name, r),
            typeName, std::move(name), r, role, enabled != FALSE
        });
    }

    return state;
}

// ── Delta computation ─────────────────────────────────────────────────────────
//
// Compares the current element list against a map of the previous frame.
// The returned DeltaMessage is empty ({} added/removed/changed) on a static
// screen, producing a tiny ~60-byte wire payload vs a full 2 KB+ frame.

using PrevMap = std::unordered_map<std::string, winbot::UiElement>;

static winbot::DeltaMessage compute_delta(const PrevMap&                      prev,
                                           const std::vector<winbot::UiElement>& current,
                                           int64_t                              timestamp,
                                           const std::string&                   window) {
    winbot::DeltaMessage delta;
    delta.timestamp = timestamp;
    delta.window    = window;

    std::unordered_set<std::string> seen;
    seen.reserve(current.size());

    for (const auto& e : current) {
        seen.insert(e.id);
        auto it = prev.find(e.id);
        if (it == prev.end()) {
            delta.added.push_back(e);
        } else if (it->second != e) {
            delta.changed.push_back(e);
        }
    }

    for (const auto& [id, _] : prev)
        if (!seen.count(id))
            delta.removed.push_back(id);

    return delta;
}

static PrevMap make_prev_map(const std::vector<winbot::UiElement>& elems) {
    PrevMap m;
    m.reserve(elems.size());
    for (const auto& e : elems) m.emplace(e.id, e);
    return m;
}

// ── CLI parsing ───────────────────────────────────────────────────────────────

struct Config {
    std::string window;
    int         fps             = 10;
    std::string bind            = "tcp://*:5555";
    bool        semantic        = false;
    bool        delta           = false;
    int         delta_full_every = 30; // force a full re-broadcast every N ticks
};

static Config parse_args(int argc, char* argv[]) {
    Config cfg;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if      ((a == "--window"   || a == "-w") && i + 1 < argc) cfg.window   = argv[++i];
        else if ((a == "--fps"      || a == "-f") && i + 1 < argc) cfg.fps      = std::stoi(argv[++i]);
        else if ((a == "--bind"     || a == "-b") && i + 1 < argc) cfg.bind     = argv[++i];
        else if  (a == "--semantic" || a == "-s")                   cfg.semantic = true;
        else if  (a == "--delta"    || a == "-d")                   cfg.delta    = true;
    }
    return cfg;
}

// ── Entry point ───────────────────────────────────────────────────────────────

int main(int argc, char* argv[]) {
    const auto cfg = parse_args(argc, argv);

    if (cfg.window.empty()) {
        std::cerr << "Usage: win-observer --window <title> "
                     "[--fps 10] [--bind tcp://*:5555] [--semantic] [--delta]\n";
        return 1;
    }
    if (cfg.fps <= 0 || cfg.fps > 120) {
        std::cerr << "[win-observer] --fps must be in [1, 120]\n";
        return 1;
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    std::cout << "[win-observer] Window   : " << cfg.window << "\n"
              << "[win-observer] FPS      : " << cfg.fps    << "\n"
              << "[win-observer] Bind     : " << cfg.bind   << "\n"
              << "[win-observer] Mode     : "
              << (cfg.semantic ? "semantic" : "full")
              << (cfg.delta    ? " + delta" : "")        << "\n";

    // ── COM ───────────────────────────────────────────────────────────────────
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        std::cerr << "[win-observer] CoInitializeEx failed: 0x"
                  << std::hex << static_cast<unsigned>(hr) << "\n";
        return 1;
    }

    ComPtr<IUIAutomation> pUia;
    hr = CoCreateInstance(CLSID_CUIAutomation, nullptr,
                          CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pUia));
    if (FAILED(hr) || !pUia) {
        std::cerr << "[win-observer] IUIAutomation creation failed: 0x"
                  << std::hex << static_cast<unsigned>(hr) << "\n";
        CoUninitialize();
        return 1;
    }

    // ── Cache request (created once, reused every tick) ───────────────────────
    ComPtr<IUIAutomationCacheRequest> pCacheReq;
    hr = pUia->CreateCacheRequest(&pCacheReq);
    if (FAILED(hr) || !pCacheReq) {
        std::cerr << "[win-observer] CreateCacheRequest failed\n";
        CoUninitialize();
        return 1;
    }
    pCacheReq->AddProperty(UIA_NamePropertyId);
    pCacheReq->AddProperty(UIA_AutomationIdPropertyId);
    pCacheReq->AddProperty(UIA_ControlTypePropertyId);
    pCacheReq->AddProperty(UIA_BoundingRectanglePropertyId);
    pCacheReq->AddProperty(UIA_IsOffscreenPropertyId);
    pCacheReq->AddProperty(UIA_IsEnabledPropertyId);

    std::cout << "[win-observer] IUIAutomation + CacheRequest ready.\n";

    // ── ZMQ PUB ───────────────────────────────────────────────────────────────
    zmq::context_t ctx{1};
    zmq::socket_t  pub{ctx, zmq::socket_type::pub};
    pub.set(zmq::sockopt::sndhwm, 10);
    pub.bind(cfg.bind);

    std::cout << "[win-observer] ZMQ PUB bound. Starting scan loop...\n";

    const auto frame_budget =
        std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>{1.0 / cfg.fps});

    PrevMap prev_map;
    int     tick      = 0;
    bool    first     = true;

    // ── Scan loop ─────────────────────────────────────────────────────────────
    while (g_running) {
        const auto tick_start = std::chrono::steady_clock::now();

        const winbot::StateMessage state =
            scan_window(pUia.Get(), pCacheReq.Get(), cfg.window, cfg.semantic);

        std::string payload;
        bool        is_delta = false;

        if (!cfg.delta || first || (tick % cfg.delta_full_every == 0)) {
            // Full frame — always on first tick, every 30 ticks, or in full mode
            const nlohmann::json j = state;
            payload  = j.dump();
            prev_map = make_prev_map(state.elements);
            first    = false;
        } else {
            // Delta frame — only publish what changed since last tick
            const auto delta = compute_delta(prev_map, state.elements,
                                             state.timestamp, state.window);
            const nlohmann::json j = delta;
            payload  = j.dump();
            prev_map = make_prev_map(state.elements);

            is_delta = true;
            const int changes =
                static_cast<int>(delta.added.size() + delta.removed.size() + delta.changed.size());
            std::cout << "[win-observer] delta  changes=" << changes
                      << "  bytes=" << payload.size() << "\n";
        }

        pub.send(zmq::buffer(payload), zmq::send_flags::dontwait);

        if (!is_delta)
            std::cout << "[win-observer] full   elements=" << state.elements.size()
                      << "  bytes=" << payload.size() << "\n";

        ++tick;
        const auto elapsed = std::chrono::steady_clock::now() - tick_start;
        if (elapsed < frame_budget)
            std::this_thread::sleep_for(frame_budget - elapsed);
    }

    // ── Graceful shutdown ─────────────────────────────────────────────────────
    std::cout << "[win-observer] Shutting down...\n";
    pub.close();
    ctx.close();
    pCacheReq.Reset();
    pUia.Reset();
    CoUninitialize();
    std::cout << "[win-observer] Clean exit.\n";
    return 0;
}
