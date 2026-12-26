// Licensed under the MIT License
// Komplete Audio 6 (Mk1) additions: definitions shared by the driver and user-mode apps.

#pragma once

// {D5BC2C3A-7D4B-4BB5-9E0C-6A1C7F0E4D61}
DEFINE_GUID(KSPROPSETID_Ka6, 0xd5bc2c3a, 0x7d4b, 0x4bb5, 0x9e, 0x0c, 0x6a, 0x1c, 0x7f, 0x0e, 0x4d, 0x61);

enum KSPROPERTY_KA6
{
    KSPROPERTY_KA6_DIRECT_MONITOR = 0, // get/set, KA6_DIRECT_MONITOR
    KSPROPERTY_KA6_STREAM_STATS = 1,   // get, KA6_STREAM_STATS
    KSPROPERTY_KA6_CAPTURE = 2,        // set (ULONG) starts a recording, get returns the next KA6_CAPTURE_BLOCK
    KSPROPERTY_KA6_SEND_TUNING = 3,    // test aid: set, KA6_SEND_TUNING, used at once
    KSPROPERTY_KA6_DEVICE_INFO = 4,    // get, KA6_DEVICE_INFO
    KSPROPERTY_KA6_OPTIONS = 5,        // get/set, KA6_OPTIONS
};

// Index of a clock source in UAC_GET_CLOCK_INFO_CONTEXT and UAC_SET_CLOCK_SOURCE_CONTEXT.
enum KA6_CLOCK_SOURCE
{
    KA6_CLOCK_INTERNAL = 0,
    KA6_CLOCK_SPDIF = 1,
    KA6_CLOCK_SOURCES = 2,
};

// How far ahead normal Windows audio is sent while no ASIO app is open.
enum KA6_WINDOWS_BUFFERING
{
    KA6_WINDOWS_BUFFERING_SAFE = 0,  // about 28 ms
    KA6_WINDOWS_BUFFERING_MEDIUM = 1, // about 14 ms
    KA6_WINDOWS_BUFFERING_LOW = 2,   // about 7 ms
    KA6_WINDOWS_BUFFERING_LEAD = 3,  // 1.5 ms, written into queued transfers like ASIO audio with a lead. Also reads input early
};

// Eighths of a millisecond. More than ASIO needs: without an ASIO app only timers and finished transfers wake the audio thread, and
// then it was measured to sleep for up to 0.93 ms.
#define KA6_WINDOWS_LEAD 12

// How audio is sent while an ASIO app is open. Windows audio uses the first way, or the second with KA6_WINDOWS_BUFFERING_LEAD.
//  - Copied into a transfer just before that is queued: KA6_ASIO_SEND_SAFE and _LOW.
//  - Written into transfers that are already queued, this many eighths of a millisecond before they play.
//    Much less delay, but it needs a host controller that reads memory just in time. Virtual ones don't.
enum KA6_ASIO_SEND
{
    KA6_ASIO_SEND_SAFE = 0, // about 7 ms
    KA6_ASIO_SEND_LOW = 1,  // about 4.5 ms
};
#define KA6_ASIO_LEAD_MIN     2
#define KA6_ASIO_LEAD_DEFAULT 16
#define KA6_ASIO_LEAD_MAX     16
#define KA6_EARLY_INPUT_WATCH 3

typedef struct KA6_OPTIONS_
{
    ULONG AsioSend;         // KA6_ASIO_SEND, or a lead of KA6_ASIO_LEAD_MIN to KA6_ASIO_LEAD_MAX. Applied at once
    ULONG WindowsBuffering; // KA6_WINDOWS_BUFFERING, applied at once
    ULONG EarlyInput;       // 1: with a lead, read input while its transfer is still running. 2: also without waiting for the next packet.
                            // KA6_EARLY_INPUT_WATCH: also stay awake for each packet while an ASIO program is open, which takes most of a core. Applied at once
    ULONG FastOutput;       // 1: with a lead at 88.2 or 96 kHz, make the KA6 start playing one packet sooner. Applied at once
} KA6_OPTIONS, *PKA6_OPTIONS;

// Reading this sends nothing to the device.
typedef struct KA6_DEVICE_INFO_
{
    ULONG FirmwareVersion;    // bcdDevice
    ULONG ClockSource;        // KA6_CLOCK_SOURCE in use
    ULONG ClockFallbacks;     // times S/PDIF was lost or unusable and the driver went back to the internal clock
    LONG  StartRequestStatus; // NTSTATUS of the vendor request sent at power-up
    ULONG FillBeforeSend;     // 1 while audio is copied just before it is queued, 0 while it is written into queued transfers
    ULONG MidiReady;          // 1 when the MIDI pipes are running
    ULONG MidiInPackets;
    ULONG MidiOutPackets;
    ULONG MidiErrors;
    ULONG AsioInUse;          // 1 while an ASIO app has the device; the reported latencies are for ASIO only then
} KA6_DEVICE_INFO, *PKA6_DEVICE_INFO;

// Zero-latency monitoring of inputs 1/2, done inside the device. Each value is 0 (off) or 1 (on).
typedef struct KA6_DIRECT_MONITOR_
{
    ULONG Enabled;  // master switch
    ULONG Output12; // send to outputs 1/2
    ULONG Output34; // send to outputs 3/4
} KA6_DIRECT_MONITOR, *PKA6_DIRECT_MONITOR;

// Test aid: channel 1 exactly as handed to USB, left aligned in 32 bits.
#define KA6_CAPTURE_SAMPLES 65536
typedef struct KA6_CAPTURE_BLOCK_
{
    ULONG Recorded; // samples recorded so far
    ULONG Count;    // samples in this block, 0 at the end
    LONG  Samples[1024];
} KA6_CAPTURE_BLOCK, *PKA6_CAPTURE_BLOCK;

// How far ahead audio is sent. All zero means automatic.
typedef struct KA6_SEND_TUNING_
{
    ULONG TransferMs; // audio in one USB transfer, 1 to 4
    ULONG Transfers;  // transfers queued, 3 to 8
    ULONG ReserveUs;  // finished audio kept back in case the mixing thread is late
} KA6_SEND_TUNING, *PKA6_SEND_TUNING;

#define KA6_EARLY_ROWS    12
#define KA6_EARLY_COLUMNS 9

// Totals since the device started. Reading them sends nothing to the device.
typedef struct KA6_STREAM_STATS_
{
    ULONG UrbFailed;        // failed audio transfers
    ULONG DropoutInDpc;     // completion handler ran too late
    ULONG DropoutElapsed;   // too long between completions
    ULONG DropoutSafety;    // audio was not ready inside the safety gap
    ULONG DropoutClient;    // audio processing took too long
    ULONG IllegalBusTime;   // bus clock read back wrong
    ULONG DriverRate;       // Hz, rate the driver believes is set
    ULONG DeviceRate;       // Hz, counted from the input over the last second
    ULONG DeviceRateMin;
    ULONG DeviceRateMax;
    ULONG FifoUnderrun;     // with FillBeforeSend: transfers sent without enough audio ready
    ULONG FifoOverrun;      // blocks thrown away because the buffer was full
    ULONG FifoFill;         // bytes waiting now
    ULONG FifoMinUs;        // least audio left in reserve in this stream
    ULONG FifoLastDryMs;    // when it last ran dry, counted from the start of that stream
    ULONG StreamMs;         // length of the current or last stream
    ULONG SendDelayUs;      // from mixing to the USB bus: reserve plus queued transfers, or the lead
    LONG  WriteMarginUs;    // writing into queued transfers: least time left before a block was due, this stream. MAXLONG: none yet
    ULONG LateWrites;       // blocks written after they were due
    ULONG LateByApp;        // of those, how many had to wait for the ASIO application
    ULONG LateByWake;       // of the others, how many followed a wake-up of our thread that came more than 0.3 ms after the last
    ULONG LateLastMs;       // when the latest one was, counted from the start of its stream
    ULONG LateLastGapUs;    // time between the last two wake-ups at the latest one
    ULONG EarlyPackets;     // input packets read before their transfer finished
    ULONG EarlyWrong;       // of those, how many turned out to have another length or content
    LONG  InputBehind;      // finished input packets (1/8 ms) that the ASIO application has not been given yet
    ULONG EarlyRestarts;    // times the ASIO application was asked to restart because early input had stopped
    // How soon input is readable while its transfer is still running. Row: eighths of a ms since the last transfer finished
    // (the last row is anything later). Column: packets of the running transfer already in memory, 0 to 8.
    ULONG EarlyInput[KA6_EARLY_ROWS][KA6_EARLY_COLUMNS];
    ULONG WindowsLate;      // blocks that Windows' mixer had not delivered when they were due. Faded out instead of playing old audio
    LONG  LateLastMarginUs; // the latest late write: how late the bus clock says it was
    LONG  LateLastAhead;    // and how many packets it was ahead of the input that had arrived by then. Above 0: it was not late
    LONG  LateLastFrames;   // and by how many ms the output transfers start after the input transfers of the same number
    ULONG LateConfirmed;    // late writes that the input agrees with
    ULONG RepeatedBlocks;   // blocks in which Windows' mixer handed over its last scrap of sound again. Silenced
    ULONG BlockFlags;       // all the flags Windows has ever sent with a block
    ULONG BlockEndLength;   // and the latest end-of-stream length that was not 0
    ULONG StreamRestarts;   // times the stream was started again because a transfer was lost
    ULONG MixerStalls;      // times the mixing thread was held up for longer than the queued transfers last
    LONG  DriftNow;         // thousandths of a sample that the output has gained on the input since the stream settled, latest average
    LONG  DriftFixed;       // samples left out (above 0) or added (below 0) so far to take such a drift back
    // Input packets that got lost while the stream was running. They are filled in, so nothing after them moves.
    ULONG DamagedPackets;   // arrived with an error
    ULONG EmptyPackets;     // arrived without an error, but with nothing in them
    ULONG DamagedStatus;    // USBD_STATUS of the latest damaged one
} KA6_STREAM_STATS, *PKA6_STREAM_STATS;
