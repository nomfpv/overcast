#pragma once
#include "common.h"
#include "settings.h"

// The settings window (Dear ImGui on its own small D3D11 swap chain).
namespace ui {
bool Init();
void Show();
void Toggle();
bool Visible();
void Render(Settings& s, bool& changed, float fps, bool& paused);
HICON AppIcon(int size);   // drawn in code
HWND Window();
// Called about every 10 ms while Windows holds the settings window in a modal loop (dragging, resizing),
// so the weather keeps running instead of freezing.
void SetModalTick(void (*tick)());
void Shutdown();
}
