// Licensed under the MIT License
// Komplete Audio 6 (Mk1) additions.

#pragma once

#include "Ka6_User.h"

// How long S/PDIF may take to lock after the user selects it.
static constexpr ULONG KA6_CLOCK_LOCK_WAIT_MS = 1000;

// How long a rate that was just left is refused, in 100 ns units.
static constexpr ULONGLONG KA6_STALE_RATE_TIME = 2ULL * 10000000;

// Why the clock is checked.
static constexpr LONG KA6_CLOCK_CHECK_REPORTED = 1; // the device reported a change: follow it
static constexpr LONG KA6_CLOCK_CHECK_POWER_UP = 2; // the device may have forgotten its settings: put them back

NONPAGED_CODE_SEG
bool Ka6IsDevice(_In_ PDEVICE_CONTEXT deviceContext);

PAGED_CODE_SEG
bool Ka6IsSupportedDevice(_In_ PDEVICE_CONTEXT deviceContext);

// Loads the options and allocates what streaming needs. Does nothing for other devices.
PAGED_CODE_SEG
NTSTATUS Ka6PrepareHardware(_In_ PDEVICE_CONTEXT deviceContext);

// Property handlers do nothing unless this is set. Clearing it waits for the one that is running.
PAGED_CODE_SEG
void Ka6SetHardwareReady(_In_ PDEVICE_CONTEXT deviceContext, _In_ bool isReady);

// Sends the vendor request NI's driver sends each time the device powers up. Its purpose is unknown and a failure is ignored.
__drv_maxIRQL(PASSIVE_LEVEL)
NONPAGED_CODE_SEG
void Ka6SendStartRequest(_In_ PDEVICE_CONTEXT deviceContext);

NONPAGED_CODE_SEG
bool Ka6IsClockMessage(_In_ UCHAR info, _In_ UCHAR attribute, _In_ USHORT value, _In_ USHORT index);

// Asks the interrupt worker thread to call Ka6ProcessClockCheck.
NONPAGED_CODE_SEG
void Ka6RequestClockCheck(_In_ PDEVICE_CONTEXT deviceContext, _In_ LONG reason);

PAGED_CODE_SEG
void Ka6ProcessClockCheck(_In_ PDEVICE_CONTEXT deviceContext);

// The clock functions below need Ka6ControlLock.
PAGED_CODE_SEG
NTSTATUS Ka6GetSelectedClock(_In_ PDEVICE_CONTEXT deviceContext, _Out_ ULONG & source);

PAGED_CODE_SEG
NTSTATUS Ka6SelectClock(_In_ PDEVICE_CONTEXT deviceContext, _In_ ULONG source);

PAGED_CODE_SEG
bool Ka6WaitForExternalClock(_In_ PDEVICE_CONTEXT deviceContext, _In_ ULONG timeoutMs);

PAGED_CODE_SEG
bool Ka6IsSupportedRate(_In_ ULONG sampleRate);

// Delay of one converter in samples, for latency reports. `measured`: half of what a cable from output to input showed with
// audio written into queued transfers. Otherwise NI's larger figure, which happens to fit copying before sending better.
PAGED_CODE_SEG
ULONG Ka6GetConverterDelay(_In_ ULONG sampleRate, _In_ bool measured);

PAGED_CODE_SEG
EVT_ACX_OBJECT_PROCESS_REQUEST Ka6EvtDeviceInfoProcessRequest;

PAGED_CODE_SEG
EVT_ACX_OBJECT_PROCESS_REQUEST Ka6EvtOptionsProcessRequest;

PAGED_CODE_SEG
EVT_ACX_OBJECT_PROCESS_REQUEST Ka6EvtDirectMonitorProcessRequest;

PAGED_CODE_SEG
EVT_ACX_OBJECT_PROCESS_REQUEST Ka6EvtStreamStatsProcessRequest;

PAGED_CODE_SEG
EVT_ACX_OBJECT_PROCESS_REQUEST Ka6EvtCaptureProcessRequest;

// Where the mixing thread should build a block of audio: the transfer itself, or separate space with FillBeforeSend.
PAGED_CODE_SEG
PUCHAR Ka6GetMixBuffer(_In_ PDEVICE_CONTEXT deviceContext, _In_ PUCHAR transferBuffer, _In_ ULONG length);

// Transfer size, queue length and reserve. False when the standard driver behavior applies.
PAGED_CODE_SEG
bool Ka6GetSendSettings(_In_ PDEVICE_CONTEXT deviceContext, _In_ ULONG bufferPeriod, _In_ bool isAsio, _Out_ PKA6_SEND_SETTINGS settings);

// Packets between the input position and the bus while input is read early: one still arriving, one kept back until it is certain.
// Setting 2 does not keep one back.
constexpr ULONG Ka6EarlyGap(ULONG earlyInput)
{
    return (earlyInput == 2) ? 1 : 2;
}

// Extra packets kept ready at 44.1 kHz. A packet holds 5 or 6 samples there, so a reserve counted in samples
// is sometimes a packet short of the wanted lead. At the other rates the packets are (nearly) all the same size.
constexpr ULONG Ka6UnevenPackets(ULONG sampleRate, ULONG leadEighths)
{
    return ((leadEighths != 0) && (sampleRate == 44100)) ? 1 : 0;
}

// Notes how long before it is due a block was written into a queued transfer.
PAGED_CODE_SEG
void Ka6RecordWrite(_In_ PDEVICE_CONTEXT deviceContext, _In_ ULONG startFrame, _In_ ULONG packet, _In_ bool waitedForApp, _In_ ULONG wakeGapUs);

// Forgets audio left over from the previous stream. Call with no transfers running.
NONPAGED_CODE_SEG
void Ka6ResetSendBuffer(_In_ PDEVICE_CONTEXT deviceContext);

PAGED_CODE_SEG
EVT_ACX_OBJECT_PROCESS_REQUEST Ka6EvtSendTuningProcessRequest;

// Takes a finished block from the mixing thread. With FillBeforeSend it is queued for Ka6FillTransfer.
NONPAGED_CODE_SEG
void Ka6FinishOutput(_In_ PDEVICE_CONTEXT deviceContext, _In_ const UCHAR * buffer, _In_ ULONG length, _In_ ULONG bytesPerBlock, _In_ ULONG bytesPerSample);

// Fills a transfer that is about to be queued.
NONPAGED_CODE_SEG
void Ka6FillTransfer(_In_ PDEVICE_CONTEXT deviceContext, _Inout_updates_bytes_(length) PUCHAR buffer, _In_ ULONG length, _In_ ULONG bytesPerBlock, _In_ ULONG bytesPerSample, _In_ ULONG sampleRate);

NONPAGED_CODE_SEG
void Ka6CaptureOutput(_In_ PDEVICE_CONTEXT deviceContext, _In_ const UCHAR * buffer, _In_ ULONG frames, _In_ ULONG bytesPerBlock, _In_ ULONG bytesPerSample);
