// Licensed under the MIT License
// The interface between the USB driver and the MIDI port driver, which runs on a child device.

#pragma once

// {5C2B8F0E-3D64-4E0B-9B27-6A0D1F4C9E72}
DEFINE_GUID(GUID_KA6_MIDI_BUS_INTERFACE, 0x5c2b8f0e, 0x3d64, 0x4e0b, 0x9b, 0x27, 0x6a, 0x0d, 0x1f, 0x4c, 0x9e, 0x72);

#define KA6_MIDI_BUS_VERSION   1
#define KA6_MIDI_MAX_SEND      256 // bytes in one Send, 64 packets
#define KA6_MIDI_HARDWARE_ID   L"KA6AUDIO\\MIDI"

// Both run at DISPATCH_LEVEL with a lock held, so they must not call back into the interface.
typedef VOID KA6_MIDI_RECEIVE(_In_ PVOID context, _In_reads_bytes_(length) const UCHAR * packets, _In_ ULONG length);
typedef VOID KA6_MIDI_SEND_READY(_In_ PVOID context);

typedef struct KA6_MIDI_BUS_INTERFACE_
{
    INTERFACE Header;

    // Null callbacks disconnect. No callback runs after that returns.
    VOID (*SetCallbacks)(_In_ PVOID busContext, _In_opt_ KA6_MIDI_RECEIVE * receive, _In_opt_ KA6_MIDI_SEND_READY * sendReady, _In_opt_ PVOID context);

    // Takes all of up to KA6_MIDI_MAX_SEND bytes of packets, or none of them. STATUS_DEVICE_BUSY: try again when sendReady is called.
    NTSTATUS (*Send)(_In_ PVOID busContext, _In_reads_bytes_(length) const UCHAR * packets, _In_ ULONG length);
} KA6_MIDI_BUS_INTERFACE, *PKA6_MIDI_BUS_INTERFACE;
