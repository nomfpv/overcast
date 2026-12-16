#pragma once
#include "common.h"
#include "settings.h"

// The settings window (Dear ImGui on its own small D3D11 swap chain).
namespace ui {
bool Init();
void Show();
void Toggle();
// The quick panel above the tray icon (left-click); closes itself when it loses focus.
void ToggleFlyout(HWND trayWnd, UINT trayId);
bool FlyoutVisible();
bool Visible();
void Render(Settings& s, bool& changed, float fps, bool& paused);
HICON AppIcon(int size);   // the icon built into the exe
HWND Window();
// True once after the user moved a weather slider or viewability: those apply at once instead of rolling in.
bool TakeHandEdit();
// Called about every 10 ms while Windows holds the settings window in a modal loop (dragging, resizing),
// so the weather keeps running instead of freezing.
void SetModalTick(void (*tick)());
void Shutdown();
// --ui-snapshot out.png [--ui-tab N] [--ui-width W --ui-height H] [--ui-search text] ...: draws the settings UI offscreen, saves a
// PNG, no window. Returns -1 when the flag is absent (see ui.cpp for the extra test flags).
int RunSnapshot(int argc, wchar_t** argv);
}
