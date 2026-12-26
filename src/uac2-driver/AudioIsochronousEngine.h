// Copyright (c) Yamaha Corporation.
// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// Define a class to manage audio streaming.

#ifndef _AUDIOISOCHRONOUSENGINE_H_
#define _AUDIOISOCHRONOUSENGINE_H_

#include <windef.h>
#include <ks.h>

#include "public.h"
#include "UAC_User.h"
#include "USBAudio.h"
#include "DeviceLayout.h"

class USBAudioStreamInterfaceGroup;

class AudioIsochronousEngine
{
  public:
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    AudioIsochronousEngine(
        _In_ PDEVICE_CONTEXT                deviceContext,
        _In_ USBAudioStreamInterfaceGroup * usbAudioStreamInterfaceGroup
    );

    virtual __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    ~AudioIsochronousEngine();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    Initialize();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    ActivateAudioInterface(
        _In_ ULONG desiredSampleRate,
        _In_ bool  forceSetSampleRate = false
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS CalculateUsbLatency(
        _Out_ PUAC_USB_LATENCY usbLatency
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    SelectAlternateInterface(
        _In_ IsoDirection direction,
        _In_ UCHAR        interfaceNumber,
        _In_ UCHAR        alternateSetting
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    SetPipeInformation();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    StartIsoStream();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    StopIsoStream();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void
    SetTerminateStream();

    // Starts the stream again after a transfer could not be sent.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Ka6RestartFailedStream();

    // Called when the hardware is released: nothing may use the device through this object afterwards.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Ka6Close();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void
    SetAccessible(
        _In_ bool accessible
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    bool // the request was sent again and has taken its references along
    IsoRequestCompletionRoutine(
        _In_ PWDF_REQUEST_COMPLETION_PARAMS completionParams,
        _In_ StreamObject *                 streamObject,
        _In_ TransferObject *               transferObject
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    AddCircuit(
        _In_ WDFDEVICE device,
        _In_ bool      isInput
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void RemoveCircuits(
        _In_ WDFDEVICE device
    );

    // Power management
    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void
    D0Entry();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void
    D0Exit();

    // Stream
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    StreamPrepareHardware(
        _In_ bool            isInput,
        _In_ ULONG           deviceIndex,
        _In_ CStreamEngine * streamEngine
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void StreamReleaseHardware(
        _In_ bool            isInput,
        _In_ ULONG           deviceIndex,
        _In_ CStreamEngine * streamEngine
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    StreamSetDataFormat(
        _In_ bool          isInput,
        _In_ ULONG         deviceIndex,
        _In_ ACXDATAFORMAT dataFormat
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    StreamSetRtPackets(
        _In_ bool                                                               isInput,
        _In_ ULONG                                                              deviceIndex,
        _Inout_updates_(packetsCount) _Inout_updates_bytes_(packetSize) PVOID * packets,
        _In_ ULONG                                                              packetsCount,
        _In_ ULONG                                                              packetSize,
        _In_ ULONG                                                              channel,
        _In_ ULONG                                                              numOfChannelsPerDevice
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void StreamUnsetRtPackets(
        _In_ bool    isInput,
        _In_ ULONG   deviceIndex,
        _In_ PVOID * packets
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    StreamRun(
        _In_ bool          isInput,
        _In_ ULONG         deviceIndex,
        _In_ ACXDATAFORMAT dataFormat
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    StreamPause(
        _In_ bool  isInput,
        _In_ ULONG deviceIndex
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Ka6AdvertiseBlocks();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Ka6StreamSetWrittenPacket(_In_ ULONG deviceIndex, _In_ ULONG packet, _In_ ULONG flags, _In_ ULONG endLength);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Ka6StreamFade(_In_ ULONG deviceIndex, _In_ bool out);

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    StreamGetCurrentPacket(
        _In_ bool    isInput,
        _In_ ULONG   deviceIndex,
        _Out_ PULONG currentPacket
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void StreamResetCurrentPacket(
        _In_ bool  isInput,
        _In_ ULONG deviceIndex
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    StreamGetCapturePacket(
        _In_ ULONG       deviceIndex,
        _Out_ PULONG     lastCapturePacket,
        _Out_ PULONGLONG qpcPacketStart
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    StreamGetPresentationPosition(
        _In_ bool        isInput,
        _In_ ULONG       deviceIndex,
        _Out_ PULONGLONG positionInBlocks,
        _Out_ PULONGLONG qpcPosition
    );

    // ASIO user-mode communication
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    bool HasAsioOwnership();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    GetAudioProperty(
        _Out_ UAC_AUDIO_PROPERTY & audioProperty
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    GetChannelInfo(
        _Inout_ PUAC_GET_CHANNEL_INFO_CONTEXT channelInfo,
        _In_ ULONG                            contextSize,
        _Out_ ULONG &                         minValueSize
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    GetClockInfo(
        _Inout_ PUAC_GET_CLOCK_INFO_CONTEXT clockInfo,
        _In_ ULONG                          contextSize,
        _Out_ ULONG &                       minValueSize
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    SetClockSource(
        _In_ PUAC_SET_CLOCK_SOURCE_CONTEXT clockSource,
        _In_ ULONG                         contextSize,
        _Out_ ULONG &                      minValueSize
    );

    // Follows the clock the device is really using: goes back to the internal clock when S/PDIF is lost, and
    // changes the sample rate when the clock has a different one. lockWaitMs is how long S/PDIF may take to lock.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    Ka6FollowClock(
        _In_ ULONG lockWaitMs,
        _In_ bool isPowerUp, // put back the clock and rate that were in use, instead of following the device
        _Out_ bool & fellBack
    );

    // Applies the send settings again after something they depend on has changed.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void Ka6RefreshSendSettings();

    bool Ka6HasAsioOwner() const { return m_asioOwner != nullptr; }

  private:
    // Until Windows has handled the notice of a rate change it can still open a stream with the previous
    // rate, which would switch the device back. Both are protected by the stream wait lock.
    ULONG     m_ka6PreviousRate{0};
    ULONGLONG m_ka6RateChangedAt{0}; // interrupt time, 100 ns units

  public:

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    ChangeSampleRate(
        _In_ ULONG desiredSampleRate
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    GetAsioOwnership(
        _In_ WDFFILEOBJECT fileObject
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    StartAsioStream(
        _In_ WDFFILEOBJECT fileObject
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    StopAsioStream(
        _In_ WDFFILEOBJECT fileObject
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    SetAsioBuffer(
        _In_ WDFFILEOBJECT fileObject,
        _In_ bool          is32bitProcess,
        _In_ ULONG         recBufferLength,
        _Inout_ PBYTE      recBuffer,
        _In_ ULONG         recBufferOffset,
        _In_ ULONG         playBufferLength,
        _In_ PBYTE         playBuffer,
        _In_ ULONG         playBufferOffset
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    UnsetAsioBuffer(
        _In_ WDFFILEOBJECT fileObject
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    ReleaseAsioOwnership(
        _In_ WDFFILEOBJECT fileObject
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    GetBufferPeriod(
        _Out_ ULONG & bufferPeriod
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    SetBufferPeriod(
        _In_ ULONG bufferPeriod
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    GetInputLatency(
        _Out_ LONG & inputLatency
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS
    GetOutputLatency(
        _Out_ LONG & outputLatency
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    FileCleanup(
        _In_ WDFFILEOBJECT fileObject
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void
    AcquireAsioWaitLock();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void
    ReleaseAsioWaitLock();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void
    AcquireStreamWaitLock();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void
    ReleaseStreamWaitLock();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void
    AcquireStreamEngineWaitLock();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    void
    ReleaseStreamEngineWaitLock();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    const AUDIO_STREAM_PROPERTY_SET & GetAudioStreamPropertySet();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    const SELECTED_INTERFACE_AND_PIPE & GetInputInterfaceAndPipe();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    const SELECTED_INTERFACE_AND_PIPE & GetOutputInterfaceAndPipe();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    const UAC_USB_LATENCY & GetUsbLatency();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    ContiguousMemory * GetContiguousMemory() const noexcept;

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    AsioBufferObject * GetAsioBufferObject() const noexcept;

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    RtPacketObject * GetRtPacketObject() const noexcept;

    // Caller must hold m_streamEngineWaitLock while calling this method and while dereferencing the returned pointer.
    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    _Requires_lock_held_(m_streamEngineWaitLock)
    CStreamEngine * GetStreamEngine(
        _In_ bool  isInput,
        _In_ ULONG deviceIndex
    ) const noexcept;

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    LONG AddRef();

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    LONG Release();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void CleanupBeforeDestroy();

    static __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    AudioIsochronousEngine * Create(
        _In_ PDEVICE_CONTEXT                deviceContext,
        _In_ USBAudioStreamInterfaceGroup * usbAudioStreamInterfaceGroup
    );

  protected:
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS IsCurrentDataFormatLocked(
        _In_ ACXDATAFORMAT dataFormat,
        _Out_ bool &       isMatched
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void BuildChannelMap();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void ReadChannelName(
        _In_ UCHAR firstName,
        _In_ ULONG channel,
        _Inout_ WCHAR (&name)[UAC_MAX_CHANNEL_NAME_LENGTH]
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS SelectPipe(
        _In_ IsoDirection direction
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS StartTransfer(
        _In_ StreamObject * streamObject,
        _In_ ULONG          index,
        _In_ IsoDirection   direction
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    NTSTATUS InitializeIsoUrb(
        _In_ StreamObject *   streamObject,
        _In_ TransferObject * transferObject,
        _In_ ULONG            numPackets
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    NTSTATUS ProcessTransferIn(
        _In_ StreamObject *   streamObject,
        _In_ TransferObject * transferObject
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    NTSTATUS ProcessTransferOut(
        _In_ StreamObject *   streamObject,
        _In_ TransferObject * transferObject
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS
    AbortPipes(
        _In_ IsoDirection direction
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Requires_lock_held_(m_streamWaitLock)
    NTSTATUS ReleaseAsioResources();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Requires_lock_held_(m_streamWaitLock)
    _Success_(NT_SUCCESS(return))
    NTSTATUS ActivateAudioInterfaceWithStreamStopped(
        _In_ ULONG desiredSampleRate
    );

    // Tells Windows about the sample rate, if it is no longer previousRate. The pin that asked for the change knows already.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    NTSTATUS NotifySampleRate(
        _In_ ULONG      previousRate,
        _In_opt_ ACXPIN requestingPin = nullptr
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Requires_lock_held_(m_streamWaitLock)
    void Ka6ApplySendSettings(
        _In_ bool isAsio
    );

    __drv_maxIRQL(DISPATCH_LEVEL)
    NONPAGED_CODE_SEG
    StreamObject * Ka6DetachStream();

    // Starts the stream if clients are counted as running but an earlier start failed.
    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Requires_lock_held_(m_streamWaitLock)
    void Ka6RestartIfStopped();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void UpdateFramesPerIrp(
        _In_ ULONG bufferPeriod,
        _In_ bool  isAsio
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void LoadSettings(
        _Out_ ULONG & sampleRate
    );

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    void SaveSettings();

    __drv_maxIRQL(PASSIVE_LEVEL)
    PAGED_CODE_SEG
    _Success_(NT_SUCCESS(return))
    NTSTATUS OpenSettingsKey(
        _Out_ WDFKEY & settingsKey
    );

    PDEVICE_CONTEXT                m_deviceContext{nullptr};
    USBAudioStreamInterfaceGroup * m_usbAudioStreamInterfaceGroup{nullptr};
    AsioBufferObject *             m_asioBufferObject{nullptr};
    ContiguousMemory *             m_contiguousMemory{nullptr};
    RtPacketObject *               m_rtPacketObject{nullptr};
    StreamObject *                 m_streamObject{nullptr};
    KSPIN_LOCK                     m_ka6StreamPointerLock{};   // for reading m_streamObject without the stream wait lock
    bool                           m_ka6IsClosed{false};       // guarded by the stream wait lock, like the next two
    ULONG                          m_ka6RestartsInRow{0};
    ULONGLONG                      m_ka6RestartedAt{0};
    AUDIO_STREAM_PROPERTY_SET      m_audioStreamPropertySet{};
    SELECTED_INTERFACE_AND_PIPE    m_inputInterfaceAndPipe{};
    SELECTED_INTERFACE_AND_PIPE    m_outputInterfaceAndPipe{};
    NTSTATUS                       m_lastActivationStatus{STATUS_UNSUCCESSFUL};
    UAC_USB_LATENCY                m_usbLatency{};
    CStreamEngine *                m_streamEngines[2][Layout.StereoPairs]{}; // [false] playback, [true] recording
    WDFWAITLOCK                    m_asioWaitLock{nullptr};
    WDFWAITLOCK                    m_streamWaitLock{nullptr};
    WDFWAITLOCK                    m_streamEngineWaitLock{nullptr};
    WDFFILEOBJECT                  m_asioOwner{};
    LONG                           m_startCounterAsio{0};
    LONG                           m_startCounterWdmAudio{0};
    LONG                           m_startCounterIsoStream{0};
    LONG                           m_referenceCounter{0};
    WCHAR                          m_inputAsioChannelName[UAC_MAX_ASIO_CHANNEL][UAC_MAX_CHANNEL_NAME_LENGTH]{};
    WCHAR                          m_outputAsioChannelName[UAC_MAX_ASIO_CHANNEL][UAC_MAX_CHANNEL_NAME_LENGTH]{};
    ACXCIRCUIT                     m_renderCircuit{nullptr};
    ACXCIRCUIT                     m_captureCircuit{nullptr};
};

#endif
