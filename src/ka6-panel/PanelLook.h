// Licensed under the MIT License
// How the control panel looks: the header, the tabs with their pages, the titled boxes and the message bar.

#pragma once

#include <windows.h>
#include <commctrl.h>

enum class MessageKind { Fine, Problem };

bool    StartLook(HINSTANCE instance); // loads the font, before the window opens
void    StopLook();
void    ShowPage(HWND window, int tab);
void    SetMessageKind(HWND window, MessageKind kind);
void    PaintPanel(HWND window, HDC dc);
void    DrawControl(const DRAWITEMSTRUCT & item);
LRESULT DrawButton(const NMCUSTOMDRAW & draw); // push buttons, check boxes and radio buttons
