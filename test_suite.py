#!/usr/bin/env python3
"""
OpenWinBot automated test suite.

Launches Calculator, Notepad, and Paint; starts win-observer + win-actuator for
each; then drives a Claude-powered agent to interact with the application and
verify the outcome.

Requires:
    pip install anthropic pyzmq
    ANTHROPIC_API_KEY environment variable set
    win-observer.exe and win-actuator.exe compiled (run build.bat first)

Usage:
    python test_suite.py
    python test_suite.py --bin-dir build/bin/Release
    python test_suite.py --tests calculator notepad      # run subset
    python test_suite.py --no-close                      # leave apps open after tests
"""

import argparse
import os
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Optional

from agent import run_agent, DEFAULT_OBS, DEFAULT_ACT

# ── Test case definitions ─────────────────────────────────────────────────────

@dataclass
class TestCase:
    name:       str                        # Short identifier (used with --tests)
    display:    str                        # Human-readable description
    app_cmd:    list                       # Command to launch the app
    window:     str                        # Partial title for --window flag
    task:       str                        # Task string given to the LLM agent
    validate:   Optional[Callable] = None  # fn(result: dict) -> (bool, str)
    settle_s:   float = 2.5               # Seconds to wait for app to appear


def _calc_validate(result: dict):
    """The agent should mention '12' — the result of 9 + 3."""
    ok   = result["success"] and "12" in result.get("summary", "")
    note = "display shows 12" if ok else "expected '12' in agent summary"
    return ok, note


def _notepad_validate(result: dict):
    ok   = result["success"] and "OpenWinBot" in result.get("summary", "")
    note = "typed successfully" if ok else "expected 'OpenWinBot' confirmed in summary"
    return ok, note


def _paint_validate(result: dict):
    ok   = result["success"]
    note = "completed without error" if ok else "agent did not complete"
    return ok, note


TEST_CASES = [
    TestCase(
        name     = "calculator",
        display  = "Calculator — arithmetic (9 + 3 = 12)",
        app_cmd  = ["calc.exe"],
        window   = "Calculator",
        task     = (
            "Use the number pad and operator buttons to compute 9 + 3. "
            "Click Nine, then Plus, then Three, then Equals. "
            "After clicking Equals, call read_state and tell me the exact "
            "number shown on the calculator display."
        ),
        validate = _calc_validate,
        settle_s = 3.0,
    ),
    TestCase(
        name     = "notepad",
        display  = "Notepad — text entry and verification",
        app_cmd  = ["notepad.exe"],
        window   = "Notepad",
        task     = (
            "Click on the text editing area (the large Edit element) to focus it, "
            "then type exactly: 'OpenWinBot verification: OK'. "
            "After typing, call read_state and confirm that the text appears "
            "in the document area."
        ),
        validate = _notepad_validate,
        settle_s = 2.0,
    ),
    TestCase(
        name     = "paint",
        display  = "Paint — toolbar exploration and tool selection",
        app_cmd  = ["mspaint.exe"],
        window   = "Paint",
        task     = (
            "First call read_state to see all available elements. "
            "List every actionable button or tool you can see in the toolbar. "
            "Then click the Pencil tool or the closest drawing/brush tool available. "
            "Finally call read_state again and confirm which tool you selected."
        ),
        validate = _paint_validate,
        settle_s = 3.5,
    ),
]

# ── Subprocess management ─────────────────────────────────────────────────────

def launch_app(cmd: list) -> subprocess.Popen:
    return subprocess.Popen(cmd, shell=True,
                             stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL)


def launch_observer(exe: Path, window: str, obs_port: int = 5555) -> subprocess.Popen:
    return subprocess.Popen(
        [str(exe),
         "--window", window,
         "--fps",    "3",
         "--bind",   f"tcp://*:{obs_port}",
         "--semantic"],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )


def launch_actuator(exe: Path, window: str,
                    act_port: int = 5556, obs_port: int = 5555) -> subprocess.Popen:
    return subprocess.Popen(
        [str(exe),
         "--window", window,
         "--bind",   f"tcp://*:{act_port}",
         "--obs",    f"tcp://localhost:{obs_port}"],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )


def terminate(*procs):
    for p in procs:
        if p and p.poll() is None:
            p.terminate()
            try:
                p.wait(timeout=3)
            except subprocess.TimeoutExpired:
                p.kill()


# ── Pretty printing ───────────────────────────────────────────────────────────

PASS  = "\033[92m PASS \033[0m"
FAIL  = "\033[91m FAIL \033[0m"
SKIP  = "\033[93m SKIP \033[0m"
BOLD  = "\033[1m"
RESET = "\033[0m"

def banner(text: str, char: str = "─", width: int = 64):
    pad = max(0, width - len(text) - 2)
    print(f"\n{char * 2} {BOLD}{text}{RESET} {char * pad}")


# ── Single test runner ────────────────────────────────────────────────────────

def run_test(tc: TestCase, obs_exe: Path, act_exe: Path,
             no_close: bool, obs_port: int, act_port: int) -> dict:

    banner(tc.display)

    app_proc = obs_proc = act_proc = None
    result   = {"success": False, "summary": "not started", "iterations": 0}

    try:
        # 1. Launch target application
        print(f"  [1/4] Launching {tc.app_cmd[0]}...")
        app_proc = launch_app(tc.app_cmd)
        time.sleep(tc.settle_s)

        # 2. Launch win-observer
        print(f"  [2/4] Starting win-observer (semantic, 3 fps)...")
        obs_proc = launch_observer(obs_exe, tc.window, obs_port)
        time.sleep(1.0)  # let ZMQ PUB settle

        # 3. Launch win-actuator with state sync
        print(f"  [3/4] Starting win-actuator (with --obs for click_id)...")
        act_proc = launch_actuator(act_exe, tc.window, act_port, obs_port)
        time.sleep(1.5)  # let state cache receive first full frame

        # 4. Run the LLM agent
        print(f"  [4/4] Running agent (Claude)...\n")
        result = run_agent(
            task     = tc.task,
            window   = tc.window,
            obs_addr = f"tcp://localhost:{obs_port}",
            act_addr = f"tcp://localhost:{act_port}",
            verbose  = True,
        )

    except Exception as e:
        result = {"success": False, "summary": str(e), "iterations": 0}
        print(f"  [!] Exception: {e}")

    finally:
        # Teardown
        print("\n  Stopping observer and actuator...")
        terminate(obs_proc, act_proc)

        if not no_close and app_proc:
            print(f"  Closing {tc.app_cmd[0]}...")
            terminate(app_proc)

    # Validation
    passed, note = True, "agent completed"
    if tc.validate:
        passed, note = tc.validate(result)

    status = PASS if passed else FAIL
    print(f"\n  Result : {status} — {note}")
    print(f"  Iters  : {result['iterations']}")
    if result.get("summary"):
        # Print first 200 chars of summary
        summary = result["summary"]
        print(f"  Summary: {summary[:200]}{'…' if len(summary) > 200 else ''}")

    return {"name": tc.name, "passed": passed, "note": note, **result}


# ── Entry point ───────────────────────────────────────────────────────────────

def main():
    parser = argparse.ArgumentParser(description="OpenWinBot automated test suite")
    parser.add_argument("--bin-dir",  default="build/bin/Release",
                        help="Directory containing win-observer.exe and win-actuator.exe")
    parser.add_argument("--tests",    nargs="*",
                        help="Names of tests to run (default: all). "
                             f"Options: {[tc.name for tc in TEST_CASES]}")
    parser.add_argument("--no-close", action="store_true",
                        help="Leave target apps open after each test")
    parser.add_argument("--obs-port", type=int, default=5555)
    parser.add_argument("--act-port", type=int, default=5556)
    args = parser.parse_args()

    # ── Locate binaries ───────────────────────────────────────────────────────
    script_dir = Path(__file__).parent
    bin_dir    = (script_dir / args.bin_dir).resolve()
    obs_exe    = bin_dir / "win-observer.exe"
    act_exe    = bin_dir / "win-actuator.exe"

    for exe in (obs_exe, act_exe):
        if not exe.exists():
            print(f"[test_suite] ERROR: {exe} not found.\n"
                  f"Run build.bat first or pass --bin-dir <path>.")
            sys.exit(1)

    # ── Check API key ─────────────────────────────────────────────────────────
    if not os.environ.get("ANTHROPIC_API_KEY"):
        print("[test_suite] ERROR: ANTHROPIC_API_KEY environment variable not set.")
        sys.exit(1)

    # ── Filter test cases ─────────────────────────────────────────────────────
    names    = set(args.tests) if args.tests else {tc.name for tc in TEST_CASES}
    selected = [tc for tc in TEST_CASES if tc.name in names]

    if not selected:
        print(f"[test_suite] No matching tests for: {args.tests}")
        sys.exit(1)

    # ── Run tests ─────────────────────────────────────────────────────────────
    print(f"\n{'='*64}")
    print(f"  {BOLD}OpenWinBot Test Suite{RESET}  ({len(selected)} test(s))")
    print(f"  Binaries : {bin_dir}")
    print(f"  Model    : claude-sonnet-4-6")
    print(f"{'='*64}")

    results = []
    for tc in selected:
        r = run_test(tc, obs_exe, act_exe,
                     no_close=args.no_close,
                     obs_port=args.obs_port,
                     act_port=args.act_port)
        results.append(r)
        time.sleep(1.5)  # brief pause between tests

    # ── Summary ───────────────────────────────────────────────────────────────
    banner("Test Summary", "═")
    passed = sum(1 for r in results if r["passed"])
    failed = len(results) - passed

    for r in results:
        status = PASS if r["passed"] else FAIL
        print(f"  {status}  {r['name']:<16}  {r['note']}")

    print(f"\n  Total: {passed}/{len(results)} passed", end="")
    if failed:
        print(f"  ({failed} FAILED)", end="")
    print("\n")

    sys.exit(0 if failed == 0 else 1)


if __name__ == "__main__":
    main()
