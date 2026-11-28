#pragma once
// Checks the PC settings that matter for a smooth, sharp stream (NVIDIA RTX Video Super Resolution, Smooth Motion,
// Chrome graphics acceleration, Windows GPU scheduling, screen refresh rate). Read-only: nothing is changed here.
#include <windows.h>
#include <string>
#include <vector>

struct SystemCheck {
    std::wstring name;   // short label
    std::wstring state;  // "ok", "warn" or "info"
    std::wstring text;   // one line on what was found and what it means
    std::wstring fix;    // what the Fix button opens: "nvidia", "chrome", "graphics", "display" or empty
};

// source: the captured window (for the fullscreen check), may be null. monitor: where FrameForge shows the game.
std::vector<SystemCheck> RunSystemChecks(HWND source, HMONITOR monitor);
// Opens the place where a setting is changed (NVIDIA App, Chrome's System settings, Windows Graphics settings).
bool OpenFix(const std::wstring& fix);
