// Copyright (c) Yamaha Corporation.
// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

/*++

Module Name:

    USBAsio.h

Abstract:

    TBD

Environment:

    TBD

--*/

#pragma once

#include "rpc.h"
#include "rpcndr.h"
#ifndef COM_NO_WINDOWS_H
#include <windows.h>
#include "ole2.h"
#endif
#include <wil/resource.h>

#include "AsioInterface.h"
#include "ComServer.h"
#include "UAC_User.h"

#include <cstdint>
#include <type_traits>

#define ERROR_MESSAGE_LENGTH      128
#define DRIVER_NAME_LENGTH        (32 - 1)
#define CLOCK_SOURCE_NAME_LENGTH  32
#define CHANNEL_INFO_NAME_LENGTH  32
#define NOTIFICATION_TIMEOUT      3000
#define ASIO_RESET_TIMEOUT        1000

enum
{
    NUMOFINPUTS = 64,
    NUMOFOUTPUTS = 64
};

class CUSBAsio : public IASIO, public CUnknown
{
  public:
    CUSBAsio(
        _In_ LPUNKNOWN unknown,
        _In_ HRESULT * result
    );

    virtual ~CUSBAsio();

    DECLARE_IUNKNOWN

    // Factory method
    static CUnknown * CreateInstance(
        _In_ LPUNKNOWN unknown,
        _In_ HRESULT * result
    );

    // IUnknown
    virtual HRESULT STDMETHODCALLTYPE NonDelegatingQueryInterface(
        _In_ REFIID   riid,
        _Out_ void ** object
    );

    // IASIO
    ASIOBool init(
        _In_ void * sysRef
    );
    void getDriverName(
        _Out_writes_z_(32) char * name
    ); // max 32 bytes incl. terminating zero

    ASIOInt32 getDriverVersion();
    void getErrorMessage(
        _Out_writes_bytes_(128) char * errorMessage
    ); // max 128 bytes incl.

    ASIOError start();
    ASIOError stop();

    ASIOError getChannels(
        _Out_ ASIOInt32 * numInputChannels,
        _Out_ ASIOInt32 * numOutpuChannels
    );
    ASIOError getLatencies(
        _Out_ ASIOInt32 * inputLatency,
        _Out_ ASIOInt32 * outputLatency
    );
    ASIOError getBufferSize(
        _Out_ ASIOInt32 * minSize,
        _Out_ ASIOInt32 * maxSize,
        _Out_ ASIOInt32 * rreferredSize,
        _Out_ ASIOInt32 * granularity
    );
    ASIOError canSampleRate(
        _In_ ASIOSampleRate sampleRate
    );
    ASIOError getSampleRate(
        _Out_ ASIOSampleRate * sampleRate
    );
    ASIOError setSampleRate(
        _In_ ASIOSampleRate sampleRate
    );
    ASIOError getClockSources(
        _Out_writes_(*numSources) ASIOClockSource * clocks,
        _Inout_ ASIOInt32 *                         numSources
    );
    ASIOError setClockSource(
        _In_ ASIOInt32 index
    );
    ASIOError getSamplePosition(
        _Out_ ASIOSamples *   samplePosition,
        _Out_ ASIOTimeStamp * timeStamp
    );
    ASIOError getChannelInfo(
        _Inout_ ASIOChannelInfo * info
    );
    ASIOError createBuffers(
        _Inout_updates_(numChannels) ASIOBufferInfo * bufferInfos,
        _In_ ASIOInt32                                numChannels,
        _In_ ASIOInt32                                bufferSize,
        _In_ ASIOCallbacks *                          callbacks
    );
    ASIOError disposeBuffers();
    ASIOError controlPanel();
    ASIOError future(
        _In_ ASIOInt32 selector,
        _Inout_ void * option
    );
    ASIOError outputReady();

    void BufferSwitch();

  private:
    bool         ThreadStart();
    void         ThreadStop();
    DWORD        GetBlockPeriodMs() const;
    void         BufferSwitchX();

    double                        m_samplePosition{0};
    double                        m_sampleRate{UAC_DEFAULT_SAMPLE_RATE};
    ASIOCallbacks *               m_callbacks{nullptr};
    ASIOTime                      m_asioTime{0};
    ASIOTimeStamp                 m_theSystemTime{0};
    long                          m_inMap[NUMOFINPUTS]{};
    long                          m_outMap[NUMOFOUTPUTS]{};
    long                          m_blockFrames{UAC_DEFAULT_ASIO_BUFFER_SIZE};
    long                          m_inputLatency{0};
    long                          m_outputLatency{0};
    ULONG                         m_activeInputs{0};
    ULONG                         m_activeOutputs{0};
    long                          m_toggle{0};
    bool                          m_isActive{false};
    bool                          m_isStarted{false};
    bool                          m_isTimeInfoMode{false};
    TCHAR                         m_errorMessage[ERROR_MESSAGE_LENGTH]{};
    bool                          m_requireSampleRateChange{0.};
    ASIOSampleRate                m_nextSampleRate{0.};
    bool                          m_isRequireAsioReset{false};
    bool                          m_isSupportDropoutDetection{false};
    LONG                          m_isRequireReportDropout{FALSE};
    bool                          m_isRequireLatencyChange{false};
    LONG                          m_outputReadyBlock{0};
    HANDLE                        m_usbDeviceHandle{INVALID_HANDLE_VALUE};
    UAC_AUDIO_PROPERTY            m_audioProperty{0};
    ULONG                         m_inAvailableChannels{0};
    ULONG                         m_outAvailableChannels{0};
    PUAC_GET_CHANNEL_INFO_CONTEXT m_channelInfo{nullptr};
    PUAC_GET_CLOCK_INFO_CONTEXT   m_clockInfo{nullptr};
    wil::critical_section         m_deviceInfoCS;
    wil::critical_section         m_clientInfoCS;
    wil::critical_section         m_recBufferCS;
    UCHAR *                       m_driverPlayBufferWithKsProperty{nullptr};
    UCHAR *                       m_driverPlayBuffer{nullptr};
    volatile UCHAR *              m_driverRecBuffer{nullptr};
    LONGLONG                      m_playReadyPosition{0};
    HANDLE                        m_notificationEvent{nullptr};
    HANDLE                        m_outputReadyEvent{nullptr};
    HANDLE                        m_deviceReadyEvent{nullptr};
    HANDLE                        m_stopEvent{nullptr};
    HANDLE                        m_workerThread{nullptr};
    volatile LONG                 m_workerThreadId{0};
    bool                          m_isWorkerLeftBehind{false}; // the last one was still in the application's callback when it was told to stop
    HANDLE                        m_asioResetEvent{nullptr};
    HANDLE                        m_terminateAsioResetEvent{nullptr};
    HANDLE                        m_asioResetThread{nullptr};
    HANDLE                        m_outputReadyBlockEvent{nullptr};

    static unsigned int __stdcall WorkerThread(
        _In_ void * Param
    );
    const ASIOCallbacks * GetCallbacks();
    static unsigned int __stdcall AsioResetThread(
        _In_ void * Param
    );

    bool IsReady() const;
    void SetErrorMessage(_In_ UINT id);
    bool GiveUpDevice(_In_ UINT id);
    bool GetLatency();
    bool ExecuteControlPanel();

    bool RequestClockInfoChange();

    bool ObtainDeviceParameter();
};
