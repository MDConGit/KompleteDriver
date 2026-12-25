// Licensed under the MIT License
// Komplete Audio 6 (Mk1): the USB side of MIDI, and the child device the MIDI port driver loads on.

#pragma once

#include "Ka6_User.h"

PAGED_CODE_SEG
NTSTATUS Ka6MidiPrepareHardware(_In_ PDEVICE_CONTEXT deviceContext);

PAGED_CODE_SEG
void Ka6MidiReleaseHardware(_In_ PDEVICE_CONTEXT deviceContext);

__drv_maxIRQL(PASSIVE_LEVEL)
NONPAGED_CODE_SEG
void Ka6MidiD0Entry(_In_ PDEVICE_CONTEXT deviceContext);

NONPAGED_CODE_SEG
void Ka6MidiD0Exit(_In_ PDEVICE_CONTEXT deviceContext);

PAGED_CODE_SEG
void Ka6MidiGetInfo(_In_ PDEVICE_CONTEXT deviceContext, _Inout_ PKA6_DEVICE_INFO info);
