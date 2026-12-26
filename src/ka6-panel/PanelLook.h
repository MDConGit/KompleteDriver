// Licensed under the MIT License
// How the control panel looks: the header, the tabs with their pages, the titled boxes and the message bar.

#pragma once

#include <windows.h>

enum class MessageKind { Fine, Problem };

void    ShowPage(HWND window, int tab);
void    SetMessageKind(HWND window, MessageKind kind);
void    PaintPanel(HWND window, HDC dc);
void    DrawTab(const DRAWITEMSTRUCT & item);
void    DrawGraph(const DRAWITEMSTRUCT & item); // of the performance test
HBRUSH  ControlColour(HDC dc, HWND control);
