// Licensed under the MIT License
// How the control panel looks: the header, the tabs with their pages, the titled boxes and the message bar.

#pragma once

#include <windows.h>
#include <commctrl.h>

enum class MessageKind { Fine, Problem };

bool    StartLook(); // before the window opens
void    StopLook();
void    SetUpLists(HWND window); // after the window opens and whenever its size changes
void    ShowPage(HWND window, int tab);
void    SetMessageKind(HWND window, MessageKind kind);
void    PaintPanel(HWND window, HDC dc);
void    DrawControl(const DRAWITEMSTRUCT & item);
LRESULT DrawButton(const NMCUSTOMDRAW & draw); // push buttons, check boxes and radio buttons
