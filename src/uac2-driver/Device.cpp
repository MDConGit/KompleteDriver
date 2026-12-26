// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// This file contains the device entry points and callbacks.

#include "Driver.h"
#include "Device.h"
#include "DeviceControl.h"
#include "Public.h"
#include "Common.h"
#include "USBAudio.h"
#include "USBAudioConfiguration.h"
#include "ContiguousMemory.h"
#include "TransferObject.h"
#include "StreamObject.h"
#include "RtPacketObject.h"
#include "AudioIsochronousEngine.h"
#include "AsioBufferObject.h"
#include "StreamEngine.h"
#include "ErrorStatistics.h"
#include "CircuitHelper.h"
#include "InterruptDataMessage.h"
#include "Ka6.h"
#include "Ka6MidiDevice.h"

#ifndef __INTELLISENSE__
#include "Device.tmh"
#endif

//
//  Local function prototypes
//

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
static NTSTATUS
Codec_SetPowerPolicy(
    _In_ WDFDEVICE device
);

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
static NTSTATUS
ReadAndSelectDescriptors(
    _In_ WDFDEVICE device
);

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
static NTSTATUS
ConfigureDevice(
    _In_ WDFDEVICE device
);

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
static NTSTATUS
SelectConfiguration(
    _In_ PDEVICE_CONTEXT deviceContext
);

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
static NTSTATUS SetInterruptPipeInformation(
    _In_ PDEVICE_CONTEXT deviceContext
);

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
USBAudioAcxDriverEvtDeviceAdd(
    WDFDRIVER /* driver */,
    PWDFDEVICE_INIT deviceInit
)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpPowerCallbacks;
    WDF_OBJECT_ATTRIBUTES        attributes;
    WDF_DEVICE_PNP_CAPABILITIES  pnpCapabilities;
    WDF_FILEOBJECT_CONFIG        fileConfig;
    ACX_DEVICEINIT_CONFIG        devInitConfig;
    ACX_DEVICE_CONFIG            deviceConfig;
    PDEVICE_CONTEXT              deviceContext;
    WDFDEVICE                    device = nullptr;
    NTSTATUS                     status = STATUS_SUCCESS;

    PAGED_CODE();

    //
    // The driver calls this DDI in its AddDevice callback before creating the PnP device.
    // ACX uses this call to add default/standard settings for the device to be created.
    //
    ACX_DEVICEINIT_CONFIG_INIT(&devInitConfig);
    RETURN_IF_FAILED(AcxDeviceInitInitialize(deviceInit, &devInitConfig));

    //
    //  Initialize the pnpPowerCallbacks structure.  Callback events for PNP
    //  and Power are specified here.  If you don't supply any callbacks,
    //  the Framework will take appropriate default actions based on whether
    //  deviceInit is initialized to be an FDO, a PDO or a filter device
    //  object.
    //
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpPowerCallbacks);
    pnpPowerCallbacks.EvtDevicePrepareHardware = USBAudioAcxDriverEvtDevicePrepareHardware;
    pnpPowerCallbacks.EvtDeviceReleaseHardware = USBAudioAcxDriverEvtDeviceReleaseHardware;
    pnpPowerCallbacks.EvtDeviceSurpriseRemoval = USBAudioAcxDriverEvtDeviceSurpriseRemoval;
    pnpPowerCallbacks.EvtDeviceD0Entry = USBAudioAcxDriverEvtDeviceD0Entry;
    pnpPowerCallbacks.EvtDeviceD0Exit = USBAudioAcxDriverEvtDeviceD0Exit;

    WdfDeviceInitSetPnpPowerEventCallbacks(deviceInit, &pnpPowerCallbacks);

    //
    // Initialize the request attributes to specify the context size and type
    // for every request created by framework for this device.
    //
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, REQUEST_CONTEXT);

    WdfDeviceInitSetRequestAttributes(deviceInit, &attributes);

    //
    // Initialize fileConfig for the call to WdfDeviceInitSetFileObjectConfig.
    // Since callbacks for Create/Close/Cleanup are not needed, initialize with WDF_NO_EVENT_CALLBACK.
    //
    WDF_FILEOBJECT_CONFIG_INIT(
        &fileConfig,
        WDF_NO_EVENT_CALLBACK,
        WDF_NO_EVENT_CALLBACK,
        WDF_NO_EVENT_CALLBACK
    );

    //
    // Call WdfDeviceInitSetFileObjectConfig to register the cleanup process for the File Object controlled by the ASIO Driver.
    // This cleanup function is also effective for the ACX Driver.
    //
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, FILE_CONTEXT);
    attributes.EvtCleanupCallback = USBAudioAcxDriverEvtFileCleanup;
    WdfDeviceInitSetFileObjectConfig(deviceInit, &fileConfig, &attributes);

    WdfDeviceInitSetIoType(deviceInit, WdfDeviceIoDirect);

    //
    // Now specify the size of device extension where we track per device
    // context.DeviceInit is completely initialized. So call the framework
    // to create the device and attach it to the lower stack.
    //
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, DEVICE_CONTEXT);

    RETURN_NTSTATUS_IF_FAILED(WdfDeviceCreate(&deviceInit, &attributes, &device));

    //
    // Get a pointer to the device context structure that we just associated
    // with the device object. We define this structure in the device.h
    // header file. GetDeviceContext is an inline function generated by
    // using the WDF_DECLARE_CONTEXT_TYPE_WITH_NAME macro in device.h.
    // This function will do the type checking and return the device context.
    // If you pass a wrong object handle it will return NULL and assert if
    // run under framework verifier mode.
    //
    deviceContext = GetDeviceContext(device);
    ASSERT(deviceContext != nullptr);
    //
    // Initialize the context.
    //
    deviceContext->Device = device;
    KeQueryPerformanceCounter(&deviceContext->PerformanceCounterFrequency);

    deviceContext->ExcludeD3Cold = WdfFalse;
    deviceContext->IsIdleStopSucceeded = FALSE;

    deviceContext->ErrorStatistics = ErrorStatistics::Create();
    RETURN_NTSTATUS_IF_TRUE(deviceContext->ErrorStatistics == nullptr, STATUS_INSUFFICIENT_RESOURCES);

    //
    // The driver calls this DDI in its AddDevice callback after creating the PnP
    // device. ACX uses this call to apply any post device settings.
    //
    ACX_DEVICE_CONFIG_INIT(&deviceConfig);
    RETURN_NTSTATUS_IF_FAILED(AcxDeviceInitialize(device, &deviceConfig));

    //
    // Tell the framework to set the SurpriseRemovalOK in the DeviceCaps so
    // that you don't get the popup in usermode (on Win2K) when you surprise
    // remove the device.
    //
    WDF_DEVICE_PNP_CAPABILITIES_INIT(&pnpCapabilities);
    pnpCapabilities.SurpriseRemovalOK = WdfTrue;
    WdfDeviceSetPnpCapabilities(device, &pnpCapabilities);

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
USBAudioAcxDriverEvtDevicePrepareHardware(
    WDFDEVICE device,
    WDFCMRESLIST /* resourceList */,
    WDFCMRESLIST /* resourceListTranslated */
)
{
    NTSTATUS                     status;
    PDEVICE_CONTEXT              deviceContext;
    WDF_OBJECT_ATTRIBUTES        attributes;

    PAGED_CODE();

    status = STATUS_SUCCESS;
    deviceContext = GetDeviceContext(device);

    deviceContext->IsPrepareHardwareSucceeded = false;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);

    attributes.ParentObject = deviceContext->Device;
    status = WdfSpinLockCreate(&attributes, &deviceContext->IsochronousRequestSpinLock);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfSpinLockCreate failed %!STATUS!", status);
        deviceContext->IsochronousRequestSpinLock = nullptr;
        return status;
    }

    status = ReadAndSelectDescriptors(device);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "ReadAndSelectDescriptors failed %!STATUS!", status);
        return status;
    }

    deviceContext->UsbAudioConfiguration = USBAudioConfiguration::Create(deviceContext, &deviceContext->UsbDeviceDescriptor);
    RETURN_NTSTATUS_IF_TRUE(deviceContext->UsbAudioConfiguration == nullptr, STATUS_INSUFFICIENT_RESOURCES);

    status = SelectConfiguration(deviceContext);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "SelectConfiguration failed %!STATUS!", status);
        return status;
    }

    //
    //  Set power policy data.
    //
    RETURN_NTSTATUS_IF_FAILED(Codec_SetPowerPolicy(device));

    //
    // Updates the connection status of the USB Bus
    //
    RETURN_NTSTATUS_IF_FAILED(RetrieveDeviceInformation(device));

    deviceContext->FramesPerMs = 8;

    // EvtDeviceReleaseHardware deletes this, and the device can be started again without being added again.
    if (deviceContext->ErrorStatistics == nullptr)
    {
        deviceContext->ErrorStatistics = ErrorStatistics::Create();
        RETURN_NTSTATUS_IF_TRUE(deviceContext->ErrorStatistics == nullptr, STATUS_INSUFFICIENT_RESOURCES);
    }

    RETURN_NTSTATUS_IF_FAILED(Ka6PrepareHardware(deviceContext));

    //
    // UsbAudioConfiguration is recreated on every EvtDevicePrepareHardware call and destroyed in EvtDeviceReleaseHardware.
    //
    // Therefore, ParseDescriptors() must be executed for every PrepareHardware/ReleaseHardware cycle.
    //
    {
        ULONG       retryCount = 0;
        const ULONG maxRetry = 30;

        //
        // Parses USB CONFIGURATION DESCRIPTOR and holds the descriptors
        // required for creating an ACX Device and streaming USB Audio.
        //
        RETURN_NTSTATUS_IF_FAILED(deviceContext->UsbAudioConfiguration->ParseDescriptors(deviceContext->UsbConfigurationDescriptor));

        //
        // Queries all control settings for the current device.
        // Immediately after connecting the device, if you make an inquiry, it
        // may return STATUS_DEVICE_BUSY. In that case, retry.
        //
        while (retryCount < maxRetry)
        {
            status = deviceContext->UsbAudioConfiguration->QueryDeviceFeatures();
            if (status != STATUS_DEVICE_BUSY)
            {
                break;
            }
            ++retryCount;
        }
        RETURN_NTSTATUS_IF_FAILED(status);

        auto usbAudioStreamInterfaceGroup = deviceContext->UsbAudioConfiguration->GetStreamInterfaceGroup();
        deviceContext->AudioEngine = AudioIsochronousEngine::Create(deviceContext, usbAudioStreamInterfaceGroup);
        RETURN_NTSTATUS_IF_TRUE_ACTION(deviceContext->AudioEngine == nullptr, status = STATUS_INSUFFICIENT_RESOURCES, status);
        RETURN_NTSTATUS_IF_FAILED(deviceContext->AudioEngine->Initialize());

        RETURN_NTSTATUS_IF_FAILED(deviceContext->AudioEngine->AddCircuit(device, false));
        RETURN_NTSTATUS_IF_FAILED(deviceContext->AudioEngine->AddCircuit(device, true));
    }

    RETURN_NTSTATUS_IF_FAILED(SetInterruptPipeInformation(deviceContext));

    RETURN_NTSTATUS_IF_FAILED(USBAudioAcxDriverStartInterruptDataReception(deviceContext));

    // Audio still works without MIDI, so a failure here is not fatal.
    NTSTATUS midiStatus = Ka6MidiPrepareHardware(deviceContext);
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "Ka6MidiPrepareHardware %!STATUS!", midiStatus);

    if (NT_SUCCESS(status))
    {
        Ka6SetHardwareReady(deviceContext, true);
        deviceContext->IsPrepareHardwareSucceeded = true;
    }

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
USBAudioAcxDriverEvtDeviceReleaseHardware(
    WDFDEVICE device,
    WDFCMRESLIST /* resourceListTranslated */
)
{
    NTSTATUS        status = STATUS_SUCCESS;
    PDEVICE_CONTEXT deviceContext;

    PAGED_CODE();

    deviceContext = GetDeviceContext(device);
    NT_ASSERT(deviceContext != nullptr);

    USBAudioAcxDriverStopInterruptDataReception(deviceContext);
    // The pipe goes away when the configuration is selected again, so it must be looked up again.
    deviceContext->InterruptInterfaceAndPipe.Pipe = nullptr;
    // Waits for a property request that is still running. Later ones are refused.
    Ka6SetHardwareReady(deviceContext, false);
    Ka6MidiReleaseHardware(deviceContext);

    // An application closing its handle uses the engine under the same lock (USBAudioAcxDriverEvtFileCleanup).
    if (deviceContext->Ka6ControlLock != nullptr)
    {
        WdfWaitLockAcquire(deviceContext->Ka6ControlLock, nullptr);
    }
    AudioIsochronousEngine * audioEngine = deviceContext->AudioEngine;
    deviceContext->AudioEngine = nullptr;
    if (audioEngine != nullptr)
    {
        audioEngine->Ka6Close();
    }
    if (deviceContext->Ka6ControlLock != nullptr)
    {
        WdfWaitLockRelease(deviceContext->Ka6ControlLock);
    }

    if (audioEngine != nullptr)
    {
        //
        // The driver uses this DDI to delete a circuit from the current device.
        //
        // Release the device's reference to the engine. Additional references held by circuit, pin, and request contexts ensure that the object remains alive until all users have completed their cleanup.
        //
        audioEngine->RemoveCircuits(device);
        audioEngine->CleanupBeforeDestroy();
        audioEngine->Release();
    }

    if (deviceContext->UsbAudioConfiguration != nullptr)
    {
        delete deviceContext->UsbAudioConfiguration;
        deviceContext->UsbAudioConfiguration = nullptr;
    }

    if (deviceContext->ErrorStatistics != nullptr)
    {
        delete deviceContext->ErrorStatistics;
        deviceContext->ErrorStatistics = nullptr;
    }

    if (deviceContext->UsbConfigurationDescriptorHandle != nullptr)
    {
        WdfObjectDelete(deviceContext->UsbConfigurationDescriptorHandle);
        deviceContext->UsbConfigurationDescriptorHandle = nullptr;
        deviceContext->UsbConfigurationDescriptor = nullptr;
    }

    if (deviceContext->DeviceNameMemory != nullptr)
    {
        WdfObjectDelete(deviceContext->DeviceNameMemory);
        deviceContext->DeviceNameMemory = nullptr;
    }
    deviceContext->DeviceName = nullptr;

    if (deviceContext->SerialNumberMemory != nullptr)
    {
        WdfObjectDelete(deviceContext->SerialNumberMemory);
        deviceContext->SerialNumberMemory = nullptr;
    }
    deviceContext->SerialNumber = nullptr;

    if (deviceContext->Pairs != nullptr)
    {
        delete[] deviceContext->Pairs;
        deviceContext->Pairs = nullptr;
    }

    deviceContext->VendorId = 0;
    deviceContext->ProductId = 0;
    deviceContext->DeviceRelease = 0;
    deviceContext->ProductName[0] = 0x00;

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID USBAudioAcxDriverEvtDeviceSurpriseRemoval(
    WDFDEVICE device
)
{
    PDEVICE_CONTEXT deviceContext;

    PAGED_CODE();

    deviceContext = GetDeviceContext(device);
    NT_ASSERT(deviceContext != nullptr);

    if (deviceContext->AudioEngine != nullptr)
    {
        deviceContext->AudioEngine->SetTerminateStream();
    }
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
USBAudioAcxDriverEvtDeviceD0Entry(
    WDFDEVICE              device,
    WDF_POWER_DEVICE_STATE previousState
)
{
    PDEVICE_CONTEXT deviceContext;

    // PASSIVE_LEVEL, but you should not make this callback function pageable.

    deviceContext = GetDeviceContext(device);
    ASSERT(deviceContext != nullptr);

    if (deviceContext->AudioEngine != nullptr)
    {
        deviceContext->AudioEngine->D0Entry();
    }

    if (deviceContext->InterruptInterfaceAndPipe.Pipe != nullptr)
    {
        NTSTATUS status = WdfIoTargetStart(WdfUsbTargetPipeGetIoTarget(deviceContext->InterruptInterfaceAndPipe.Pipe));
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "WdfIoTargetStart %!STATUS!", status);
    }

    Ka6SendStartRequest(deviceContext);
    Ka6MidiD0Entry(deviceContext);

    // The device may have lost its clock settings while it was powered down.
    if (previousState != WdfPowerDeviceD3Final)
    {
        Ka6RequestClockCheck(deviceContext, KA6_CLOCK_CHECK_POWER_UP);
    }

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
USBAudioAcxDriverEvtDeviceD0Exit(
    WDFDEVICE              device,
    WDF_POWER_DEVICE_STATE targetState
)
{
    NTSTATUS        status = STATUS_SUCCESS;
    POWER_ACTION    powerAction;
    PDEVICE_CONTEXT deviceContext;

    PAGED_CODE();

    powerAction = WdfDeviceGetSystemPowerAction(device);

    deviceContext = GetDeviceContext(device);
    ASSERT(deviceContext != nullptr);

    if (deviceContext->AudioEngine != nullptr)
    {
        deviceContext->AudioEngine->D0Exit();
    }

    if (deviceContext->InterruptInterfaceAndPipe.Pipe != nullptr)
    {
        WdfIoTargetStop(WdfUsbTargetPipeGetIoTarget(deviceContext->InterruptInterfaceAndPipe.Pipe), WdfIoTargetCancelSentIo);
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_INTERRUPTTRANSFER, "WdfIoTargetStop");
    }
    Ka6MidiD0Exit(deviceContext);

    //
    // Update the power policy D3-cold info for Connected Standby.
    //
    if (targetState == WdfPowerDeviceD3 && powerAction == PowerActionNone)
    {
        WDF_TRI_STATE       excludeD3Cold = WdfTrue;
        ACX_DX_EXIT_LATENCY latency;

        //
        // Get the current exit latency.
        //
        latency = AcxDeviceGetCurrentDxExitLatency(device, WdfDeviceGetSystemPowerAction(device), targetState);

        //
        // If the current exit latency for the ACX device is responsive
        // (not instant or fast) then D3-cold does not need to be excluded.
        // Otherwise, D3-cold should be excluded because if the hardware
        // goes into this state it will take too long to go back into D0
        // and respond.
        //
        if (latency == AcxDxExitLatencyResponsive)
        {
            excludeD3Cold = WdfFalse;
        }

        if (deviceContext->ExcludeD3Cold != excludeD3Cold)
        {
            deviceContext->ExcludeD3Cold = excludeD3Cold;

            RETURN_NTSTATUS_IF_FAILED(Codec_SetPowerPolicy(device));
        }
    }

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
static NTSTATUS
Codec_SetPowerPolicy(
    WDFDEVICE device
)
{
    NTSTATUS        status = STATUS_SUCCESS;
    PDEVICE_CONTEXT deviceContext;

    PAGED_CODE();

    deviceContext = GetDeviceContext(device);
    NT_ASSERT(deviceContext != nullptr);

    //
    // Init the idle policy structure.
    //
    WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS idleSettings;
    WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS_INIT(&idleSettings, IdleCannotWakeFromS0);
    idleSettings.IdleTimeout = IDLE_POWER_TIMEOUT;
    idleSettings.IdleTimeoutType = SystemManagedIdleTimeoutWithHint;
    idleSettings.ExcludeD3Cold = deviceContext->ExcludeD3Cold;

    if (deviceContext->UsbAudioConfiguration->HasInterruptDataMessageInterfaces())
    {
        //
        // To receive interrupt data messages from the device, configure the device so that its power state always remains at D0.
        //
        idleSettings.Enabled = WdfFalse;
        idleSettings.UserControlOfIdleSettings = IdleDoNotAllowUserControl;
    }
    else
    {
        //
        // Idle power-down is off unless the user or OEM turns it on, as with the
        // in-box USB Audio 2.0 class driver. Some devices drop off the bus when
        // they are resumed from selective suspend.
        //
        // With WdfUseDefault and IdleAllowUserControl, the framework takes the
        // default from WdfDefaultIdleInWorkingState, which the INF sets to 0, and
        // then applies the user's saved Device Manager choice. WdfTrue would
        // ignore both, so the user's choice would be lost on the next start.
        //
        idleSettings.Enabled = WdfUseDefault;
        idleSettings.UserControlOfIdleSettings = IdleAllowUserControl;
    }

    RETURN_NTSTATUS_IF_FAILED(WdfDeviceAssignS0IdleSettings(device, &idleSettings));

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS
RetrieveDeviceInformation(
    WDFDEVICE device
)
{
    PDEVICE_CONTEXT            deviceContext;
    WDF_USB_DEVICE_INFORMATION info;
    NTSTATUS                   status;
    PAGED_CODE();

    deviceContext = GetDeviceContext(device);

    WDF_USB_DEVICE_INFORMATION_INIT(&info);

    //
    // Retrieve USBD version information, port driver capabilities and device
    // capabilities such as speed, power, etc.
    //
    status = WdfUsbTargetDeviceRetrieveInformation(deviceContext->UsbDevice, &info);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! failed %!STATUS!", status);
        return status;
    }
    if ((info.Traits & WDF_USB_DEVICE_TRAIT_AT_HIGH_SPEED) == 0)
    {
        // Everything after this counts on eight packets per millisecond. An old USB 1.1 hub would cause this.
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "The device is not connected at high speed.");
        return STATUS_NOT_SUPPORTED;
    }

    return STATUS_SUCCESS;
}

PAGED_CODE_SEG
static _Use_decl_annotations_
NTSTATUS
ReadAndSelectDescriptors(
    WDFDEVICE device
)
{
    NTSTATUS        status;
    PDEVICE_CONTEXT deviceContext;

    PAGED_CODE();

    //
    //  initialize variables
    //
    deviceContext = GetDeviceContext(device);

    //
    //  Create a USB device handle so that we can communicate with the
    //  underlying USB stack. The WDFUSBDEVICE handle is used to query,
    //  configure, and manage all aspects of the USB device.
    //  These aspects include device properties, bus properties,
    //  and I/O creation and synchronization. We only create device the first
    //  the PrepareHardware is called. If the device is restarted by pnp manager
    //  for resource re balance, we will use the same device handle but then select
    //  the interfaces again because the USB stack could reconfigure the device on
    //  restart.
    //
    if (deviceContext->UsbDevice == nullptr)
    {
        WDF_USB_DEVICE_CREATE_CONFIG config;

        WDF_USB_DEVICE_CREATE_CONFIG_INIT(&config, USBD_CLIENT_CONTRACT_VERSION_602);

        status = WdfUsbTargetDeviceCreateWithParameters(device, &config, WDF_NO_OBJECT_ATTRIBUTES, &deviceContext->UsbDevice);
        if (!NT_SUCCESS(status))
        {
            TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! WdfUsbTargetDeviceCreateWithParameters failed with Status code %!STATUS!", status);
            return status;
        }
    }

    WdfUsbTargetDeviceGetDeviceDescriptor(deviceContext->UsbDevice, &deviceContext->UsbDeviceDescriptor);

    status = ConfigureDevice(device);

    return status;
}

PAGED_CODE_SEG
static _Use_decl_annotations_
NTSTATUS
ConfigureDevice(
    WDFDEVICE device
)
{
    USHORT                        size = 0;
    NTSTATUS                      status;
    PDEVICE_CONTEXT               deviceContext;
    PUSB_CONFIGURATION_DESCRIPTOR configurationDescriptor = nullptr;
    WDF_OBJECT_ATTRIBUTES         attributes;
    WDFMEMORY                     memory = nullptr;

    PAGED_CODE();

    //
    //  initialize the variables
    //
    configurationDescriptor = nullptr;
    deviceContext = GetDeviceContext(device);

    deviceContext->UsbConfigurationDescriptor = nullptr;
    deviceContext->UsbConfigurationDescriptorHandle = nullptr;

    auto configureDeviceScope = wil::scope_exit([&]() {
        if (!NT_SUCCESS(status) && (memory != nullptr))
        {
            WdfObjectDelete(memory);
        }
    });

    //
    //  Read the first configuration descriptor
    //  This requires two steps:
    //  1. Ask the WDFUSBDEVICE how big it is
    //  2. Allocate it and get it from the WDFUSBDEVICE
    //
    status = WdfUsbTargetDeviceRetrieveConfigDescriptor(deviceContext->UsbDevice, nullptr, &size);

    if (status != STATUS_BUFFER_TOO_SMALL || size == 0)
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! failed %!STATUS!", status);
        return status;
    }

    //
    //  Create a memory object and specify usbdevice as the parent so that
    //  it will be freed automatically.
    //
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);

    attributes.ParentObject = device;

    status = WdfMemoryCreate(&attributes, NonPagedPoolNx, DRIVER_TAG, size, &memory, (PVOID *)&configurationDescriptor);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! failed %!STATUS!", status);
        return status;
    }
    RtlZeroMemory(configurationDescriptor, size);

    status = WdfUsbTargetDeviceRetrieveConfigDescriptor(deviceContext->UsbDevice, configurationDescriptor, &size);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "%!FUNC! failed %!STATUS!", status);
        return status;
    }

    deviceContext->UsbConfigurationDescriptor = configurationDescriptor;
    deviceContext->UsbConfigurationDescriptorHandle = memory;

    return status;
}

VOID USBAudioAcxDriverEvtPipeContextCleanup(
    IN WDFOBJECT wdfObject
)
{
    //
    // EvtCleanupCallback for WDFUSBPIPE is always called at IRQL <= DISPATCH_LEVEL
    //

    WDFUSBPIPE    pipe;
    PPIPE_CONTEXT pipeContext = nullptr;

    pipe = (WDFUSBPIPE)wdfObject;
    pipeContext = GetPipeContext(pipe);
    if ((pipeContext != nullptr) && (pipeContext->SelectedInterfaceAndPipe != nullptr))
    {
        pipeContext->SelectedInterfaceAndPipe->UsbInterface = 0;
        pipeContext->SelectedInterfaceAndPipe->SelectedAlternateSetting = 0;
        pipeContext->SelectedInterfaceAndPipe->NumberConfiguredPipes = 0;
        pipeContext->SelectedInterfaceAndPipe->MaximumTransferSize = 0;
        pipeContext->SelectedInterfaceAndPipe->Pipe = nullptr;
    }
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
const char *
GetDirectionString(
    _In_ IsoDirection direction
)
{
    const char * directionNames[] = {
        "In",
        "Out",
    };

    ASSERT(toULONG(direction) < toULONG(IsoDirection::NumOfIsoDirection));

    return directionNames[toULONG(direction)];
}

PAGED_CODE_SEG
static _Use_decl_annotations_
NTSTATUS SelectConfiguration(
    PDEVICE_CONTEXT deviceContext
)
{
    NTSTATUS                            status = STATUS_SUCCESS;
    PWDF_USB_INTERFACE_SETTING_PAIR     settingPairs = nullptr;
    WDF_USB_DEVICE_SELECT_CONFIG_PARAMS configParams;

    _IRQL_limited_to_(PASSIVE_LEVEL);

    PAGED_CODE();

    auto selectConfigurationScope = wil::scope_exit([&]() {
        if (settingPairs != nullptr)
        {
            delete[] settingPairs;
            settingPairs = nullptr;
        }
    });

    // Select the first configuration of the device, using the first alternate
    // setting of each interface
    UCHAR numInterfaces = WdfUsbTargetDeviceGetNumInterfaces(deviceContext->UsbDevice);

    settingPairs = new (POOL_FLAG_NON_PAGED, DRIVER_TAG) WDF_USB_INTERFACE_SETTING_PAIR[numInterfaces];
    RETURN_NTSTATUS_IF_TRUE_ACTION(settingPairs == nullptr, status = STATUS_INSUFFICIENT_RESOURCES, status);
    RtlZeroMemory(settingPairs, sizeof(WDF_USB_INTERFACE_SETTING_PAIR) * numInterfaces);
    for (UCHAR interfaceIndex = 0; interfaceIndex < numInterfaces; interfaceIndex++)
    {
        settingPairs[interfaceIndex].UsbInterface = WdfUsbTargetDeviceGetInterface(deviceContext->UsbDevice, interfaceIndex);

        //
        //  Select alternate setting zero on all interfaces.
        //
        settingPairs[interfaceIndex].SettingIndex = 0;
    }
    WDF_USB_DEVICE_SELECT_CONFIG_PARAMS_INIT_MULTIPLE_INTERFACES(&configParams, numInterfaces, settingPairs);
    status = WdfUsbTargetDeviceSelectConfig(deviceContext->UsbDevice, WDF_NO_OBJECT_ATTRIBUTES, &configParams);
    RETURN_NTSTATUS_IF_FAILED_MSG(status, "WdfUsbTargetDeviceSelectConfig failed");

    deviceContext->Pairs = settingPairs;
    settingPairs = nullptr;
    deviceContext->NumberOfConfiguredInterfaces = configParams.Types.MultiInterface.NumberOfConfiguredInterfaces;

    return status;
}

PAGED_CODE_SEG
static _Use_decl_annotations_
NTSTATUS SetInterruptPipeInformation(
    PDEVICE_CONTEXT deviceContext
)
{
    NTSTATUS status = STATUS_SUCCESS;

    PAGED_CODE();

    if (deviceContext->InterruptInterfaceAndPipe.Pipe == nullptr)
    {
        WDFUSBINTERFACE usbInterface = nullptr;

        UCHAR numInterfaces = WdfUsbTargetDeviceGetNumInterfaces(deviceContext->UsbDevice);
        for (UCHAR interfaceIndex = 0; interfaceIndex < numInterfaces; interfaceIndex++)
        {
            if (WdfUsbInterfaceGetInterfaceNumber(deviceContext->Pairs[interfaceIndex].UsbInterface) == Layout.ControlInterface)
            {
                usbInterface = deviceContext->Pairs[interfaceIndex].UsbInterface;
                break;
            }
        }
        if (usbInterface != nullptr)
        {
            UCHAR numberConfiguredPipes = WdfUsbInterfaceGetNumConfiguredPipes(usbInterface);

            for (UCHAR pipeIndex = 0; pipeIndex < numberConfiguredPipes; pipeIndex++)
            {
                WDFUSBPIPE               pipe;
                WDF_USB_PIPE_INFORMATION pipeInfo;

                WDF_USB_PIPE_INFORMATION_INIT(&pipeInfo);
                pipe = WdfUsbInterfaceGetConfiguredPipe(usbInterface, pipeIndex, &pipeInfo);
                if (pipe != nullptr)
                {
                    if (pipeInfo.EndpointAddress == Layout.InterruptEndpoint)
                    {
                        WdfUsbTargetPipeSetNoMaximumPacketSizeCheck(pipe);
                        deviceContext->InterruptInterfaceAndPipe.Pipe = pipe;
                        deviceContext->InterruptInterfaceAndPipe.PipeInfo = pipeInfo;
                        deviceContext->InterruptInterfaceAndPipe.MaximumTransferSize = 0;
                        break;
                    }
                }
            }
        }
    }

    return status;
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
NTSTATUS SendUrbSyncWithTimeout(
    PDEVICE_CONTEXT deviceContext,
    PURB            urb,
    ULONG           msTimeout
)
{
    NTSTATUS                 status = STATUS_SUCCESS;
    WDF_REQUEST_SEND_OPTIONS sendOptions;

    WDF_REQUEST_SEND_OPTIONS_INIT(&sendOptions, WDF_REQUEST_SEND_OPTION_TIMEOUT);

    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&sendOptions, WDF_REL_TIMEOUT_IN_MS(msTimeout));

    status = WdfUsbTargetDeviceSendUrbSynchronously(deviceContext->UsbDevice, nullptr, &sendOptions, urb);

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
ULONG
GetCurrentFrame(
    PDEVICE_CONTEXT deviceContext
)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG    currentFrameNumber = 0;

    PAGED_CODE();

    status = WdfUsbTargetDeviceRetrieveCurrentFrameNumber(deviceContext->UsbDevice, &currentFrameNumber);
    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_DEVICE, "WdfUsbTargetDeviceRetrieveCurrentFrameNumber failed %!STATUS!", status);
        currentFrameNumber = 0;
    }

    return currentFrameNumber;
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
ULONGLONG
USBAudioAcxDriverStreamGetCurrentTime(
    PDEVICE_CONTEXT deviceContext,
    PULONGLONG      qpcPosition
)
{
    ULONGLONG     currentTime = 0ULL;
    LARGE_INTEGER qpc = KeQueryPerformanceCounter(nullptr);

    if (deviceContext != nullptr)
    {
        currentTime = KSCONVERT_PERFORMANCE_TIME(deviceContext->PerformanceCounterFrequency.QuadPart, qpc);
        if (qpcPosition != nullptr)
        {
            *qpcPosition = (ULONGLONG)qpc.QuadPart;
        }
    }

    return currentTime;
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
ULONGLONG
USBAudioAcxDriverStreamGetCurrentTimeUs(
    PDEVICE_CONTEXT deviceContext,
    PULONGLONG      qpcCPosition
)
{
    ULONGLONG currentTime = USBAudioAcxDriverStreamGetCurrentTime(deviceContext, qpcCPosition) / 10;

    return currentTime;
}

//
// What a property may carry in one of its two buffers.
//
struct Ka6Buffer
{
    ULONG Minimum;
    ULONG Maximum;
};
static constexpr Ka6Buffer c_Ka6None{0, 0};
static constexpr Ka6Buffer c_Ka6Any{0, MAXULONG}; // a size of 0 asks how much is needed

template <typename T>
static constexpr Ka6Buffer c_Ka6Exactly{sizeof(T), sizeof(T)};

template <typename T>
static constexpr Ka6Buffer c_Ka6AtLeast{sizeof(T), MAXULONG};

PAGED_CODE_SEG
static bool Ka6IsBufferAllowed(_In_opt_ const void * buffer, _In_ ULONG size, _In_ const Ka6Buffer & allowed)
{
    PAGED_CODE();

    return (size >= allowed.Minimum) && (size <= allowed.Maximum) && ((buffer != nullptr) || (size == 0)) && ((buffer == nullptr) || (allowed.Maximum != 0));
}

//
// Checks a property request and returns the engine it is for, or nullptr with the reason in status.
//
PAGED_CODE_SEG
static AudioIsochronousEngine * Ka6OpenProperty(
    _In_ WDFOBJECT                 object,
    _In_ WDFREQUEST                request,
    _In_ ACX_PROPERTY_VERB         verb,
    _In_ const Ka6Buffer &         control,
    _In_ const Ka6Buffer &         value,
    _Out_ ACX_REQUEST_PARAMETERS & params,
    _Out_ NTSTATUS &               status
)
{
    PAGED_CODE();

    ACX_REQUEST_PARAMETERS_INIT(&params);
    AcxRequestGetParameters(request, &params);

    const CODEC_CIRCUIT_CONTEXT * circuitContext = GetCircuitContext(static_cast<ACXCIRCUIT>(object));
    const auto &                  property = params.Parameters.Property;
    if ((circuitContext == nullptr) || (params.Type != AcxRequestTypeProperty) || (property.Verb != verb) ||
        !Ka6IsBufferAllowed(property.Control, property.ControlCb, control) || !Ka6IsBufferAllowed(property.Value, property.ValueCb, value))
    {
        ASSERT(FALSE);
        status = STATUS_INVALID_PARAMETER;
        return nullptr;
    }
    status = STATUS_NOT_SUPPORTED;
    return circuitContext->AudioIsochronousEngine;
}

PAGED_CODE_SEG
static void Ka6CloseProperty(_In_ WDFREQUEST request, _In_ NTSTATUS status, _In_ ULONG_PTR outDataCb, _In_z_ const char * name)
{
    PAGED_CODE();

    if (!NT_SUCCESS(status))
    {
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DEVICE, "%s %!STATUS!", name, status);
    }
    WdfRequestCompleteWithInformation(request, status, outDataCb);
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverGetAudioProperty(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbGet, c_Ka6None, c_Ka6AtLeast<UAC_AUDIO_PROPERTY>, params, status);
    if (audioEngine != nullptr)
    {
        PUAC_AUDIO_PROPERTY audioProperty = static_cast<PUAC_AUDIO_PROPERTY>(params.Parameters.Property.Value);
        RtlZeroMemory(audioProperty, sizeof(*audioProperty));
        status = audioEngine->GetAudioProperty(*audioProperty);
        if (NT_SUCCESS(status))
        {
            audioProperty->ProductName[UAC_MAX_PRODUCT_NAME_LENGTH - 1] = L'\0';
            outDataCb = sizeof(*audioProperty);
        }
    }
    Ka6CloseProperty(request, status, outDataCb, "GetAudioProperty");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverGetChannelInfo(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbGet, c_Ka6None, c_Ka6Any, params, status);
    if (audioEngine != nullptr)
    {
        ULONG                         minValueSize = 0;
        PUAC_GET_CHANNEL_INFO_CONTEXT channelInfo = static_cast<PUAC_GET_CHANNEL_INFO_CONTEXT>(params.Parameters.Property.Value);

        status = audioEngine->GetChannelInfo(channelInfo, params.Parameters.Property.ValueCb, minValueSize);
        if (NT_SUCCESS(status) || (status == STATUS_BUFFER_OVERFLOW) || (status == STATUS_BUFFER_TOO_SMALL))
        {
            outDataCb = minValueSize;
        }
    }
    Ka6CloseProperty(request, status, outDataCb, "GetChannelInfo");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverGetClockInfo(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbGet, c_Ka6None, c_Ka6Any, params, status);
    if (audioEngine != nullptr)
    {
        ULONG                       minValueSize = 0;
        PUAC_GET_CLOCK_INFO_CONTEXT clockInfo = (PUAC_GET_CLOCK_INFO_CONTEXT)(params.Parameters.Property.Value);

        status = audioEngine->GetClockInfo(clockInfo, params.Parameters.Property.ValueCb, minValueSize);
        if (NT_SUCCESS(status) || (status == STATUS_BUFFER_OVERFLOW) || (status == STATUS_BUFFER_TOO_SMALL))
        {
            outDataCb = minValueSize;
        }
    }
    Ka6CloseProperty(request, status, outDataCb, "GetClockInfo");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverSetClockSource(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbSet, c_Ka6None, c_Ka6AtLeast<UAC_SET_CLOCK_SOURCE_CONTEXT>, params, status);
    if (audioEngine != nullptr)
    {
        ULONG                         minValueSize = 0;
        PUAC_SET_CLOCK_SOURCE_CONTEXT clockSource = (PUAC_SET_CLOCK_SOURCE_CONTEXT)params.Parameters.Property.Value;

        status = audioEngine->SetClockSource(clockSource, params.Parameters.Property.ValueCb, minValueSize);
        outDataCb = minValueSize;
    }
    Ka6CloseProperty(request, status, outDataCb, "SetClockSource");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverChangeSampleRate(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbSet, c_Ka6None, c_Ka6AtLeast<ULONG>, params, status);
    if (audioEngine != nullptr)
    {
        const ULONG desiredSampleRate = *(static_cast<ULONG *>(params.Parameters.Property.Value));
        const bool  isSupported = (audioEngine->GetAudioStreamPropertySet().AudioProperty.SupportedSampleRate & GetSampleRateMask(desiredSampleRate)) != 0;
        status = isSupported ? audioEngine->ChangeSampleRate(desiredSampleRate) : STATUS_INVALID_PARAMETER;
    }
    Ka6CloseProperty(request, status, outDataCb, "ChangeSampleRate");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverGetAsioOwnership(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbSet, c_Ka6None, c_Ka6None, params, status);
    if (audioEngine != nullptr)
    {
        status = audioEngine->GetAsioOwnership(WdfRequestGetFileObject(request));
    }
    Ka6CloseProperty(request, status, outDataCb, "GetAsioOwnership");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverStartAsioStream(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbSet, c_Ka6None, c_Ka6None, params, status);
    if (audioEngine != nullptr)
    {
        status = audioEngine->StartAsioStream(WdfRequestGetFileObject(request));
    }
    Ka6CloseProperty(request, status, outDataCb, "StartAsioStream");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverStopAsioStream(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbSet, c_Ka6None, c_Ka6None, params, status);
    if (audioEngine != nullptr)
    {
        status = audioEngine->StopAsioStream(WdfRequestGetFileObject(request));
    }
    Ka6CloseProperty(request, status, outDataCb, "StopAsioStream");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverSetAsioBuffer(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbSet, c_Ka6AtLeast<UAC_ASIO_PLAY_BUFFER_HEADER>, c_Ka6AtLeast<UAC_ASIO_REC_BUFFER_HEADER>, params, status);
    if (audioEngine != nullptr)
    {
        PIRP irp = WdfRequestWdmGetIrp(request);

        IF_TRUE_ACTION_JUMP(irp == nullptr, status = STATUS_INVALID_PARAMETER;, Exit);
        IF_TRUE_ACTION_JUMP(irp->RequestorMode != UserMode, status = STATUS_INVALID_USER_BUFFER;, Exit);

        PIO_STACK_LOCATION irpStack = IoGetCurrentIrpStackLocation(irp);
        PBYTE              inBuffer = (PBYTE)irpStack->Parameters.DeviceIoControl.Type3InputBuffer;
        PBYTE              outBuffer = (PBYTE)irp->UserBuffer;
        ULONG              inBufferLength = irpStack->Parameters.DeviceIoControl.InputBufferLength;
        ULONG              outBufferLength = irpStack->Parameters.DeviceIoControl.OutputBufferLength;
#ifdef _WIN64
        const bool is32bitProcess = (IoIs32bitProcess(irp) != FALSE);
#else // _WIN64
        const bool is32bitProcess = true;
#endif

        status = audioEngine->SetAsioBuffer(
            WdfRequestGetFileObject(request),
            is32bitProcess,
            static_cast<ULONG>(outBufferLength),
            (PBYTE)outBuffer,
            0,
            static_cast<ULONG>(inBufferLength),
            (PBYTE)inBuffer,
            sizeof(KSPROPERTY)
        );
        if (NT_SUCCESS(status))
        {
            outDataCb = params.Parameters.Property.ValueCb;
        }
    }

Exit:
    Ka6CloseProperty(request, status, outDataCb, "SetAsioBuffer");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverUnsetAsioBuffer(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbSet, c_Ka6None, c_Ka6None, params, status);
    if (audioEngine != nullptr)
    {
        status = audioEngine->UnsetAsioBuffer(WdfRequestGetFileObject(request));
    }
    Ka6CloseProperty(request, status, outDataCb, "UnsetAsioBuffer");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverReleaseAsioOwnership(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbSet, c_Ka6None, c_Ka6None, params, status);
    if (audioEngine != nullptr)
    {
        status = audioEngine->ReleaseAsioOwnership(WdfRequestGetFileObject(request));
    }
    Ka6CloseProperty(request, status, outDataCb, "ReleaseAsioOwnership");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverGetBufferPeriod(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbGet, c_Ka6None, c_Ka6Exactly<ULONG>, params, status);
    if (audioEngine != nullptr)
    {
        ULONG * bufferPeriod = static_cast<ULONG *>(params.Parameters.Property.Value);

        *bufferPeriod = 0;
        status = audioEngine->GetBufferPeriod(*bufferPeriod);
        if (NT_SUCCESS(status))
        {
            outDataCb = sizeof(ULONG);
        }
    }
    Ka6CloseProperty(request, status, outDataCb, "GetBufferPeriod");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverSetBufferPeriod(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbSet, c_Ka6None, c_Ka6Exactly<ULONG>, params, status);
    if (audioEngine != nullptr)
    {
        const ULONG bufferPeriod = *static_cast<ULONG *>(params.Parameters.Property.Value);
        const bool  isSupported = (bufferPeriod >= UAC_MIN_ASIO_PERIOD_SAMPLES) && (bufferPeriod <= UAC_MAX_ASIO_PERIOD_SAMPLES);
        status = isSupported ? audioEngine->SetBufferPeriod(bufferPeriod) : STATUS_INVALID_PARAMETER;
    }
    Ka6CloseProperty(request, status, outDataCb, "SetBufferPeriod");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverGetInputLatency(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbGet, c_Ka6None, c_Ka6Exactly<LONG>, params, status);
    if (audioEngine != nullptr)
    {
        LONG * latency = static_cast<LONG *>(params.Parameters.Property.Value);
        *latency = 0;
        status = audioEngine->GetInputLatency(*latency);
        outDataCb = NT_SUCCESS(status) ? sizeof(LONG) : 0;
    }
    Ka6CloseProperty(request, status, outDataCb, "GetInputLatency");
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID EvtUSBAudioAcxDriverGetOutputLatency(
    WDFOBJECT  object,
    WDFREQUEST request
)
{
    NTSTATUS               status = STATUS_SUCCESS;
    ULONG_PTR              outDataCb = 0;
    ACX_REQUEST_PARAMETERS params{};

    PAGED_CODE();

    AudioIsochronousEngine * audioEngine = Ka6OpenProperty(object, request, AcxPropertyVerbGet, c_Ka6None, c_Ka6Exactly<LONG>, params, status);
    if (audioEngine != nullptr)
    {
        LONG * latency = static_cast<LONG *>(params.Parameters.Property.Value);
        *latency = 0;
        status = audioEngine->GetOutputLatency(*latency);
        outDataCb = NT_SUCCESS(status) ? sizeof(LONG) : 0;
    }
    Ka6CloseProperty(request, status, outDataCb, "GetOutputLatency");
}

NONPAGED_CODE_SEG
_Use_decl_annotations_
VOID USBAudioAcxDriverEvtIsoRequestCompletionRoutine(
    WDFREQUEST /* request */,
    WDFIOTARGET /* target */,
    PWDF_REQUEST_COMPLETION_PARAMS completionParams,
    WDFCONTEXT                     context
)
{
    PISOCHRONOUS_REQUEST_CONTEXT requestContext = (PISOCHRONOUS_REQUEST_CONTEXT)context;
    bool                         resent = false;

    WdfSpinLockAcquire(requestContext->IsochronousRequestSpinLock);
    AudioIsochronousEngine * audioIsochronousEngine = requestContext->AudioIsochronousEngine;
    StreamObject *           streamObject = requestContext->StreamObject;
    TransferObject *         transferObject = requestContext->TransferObject;
    WDFWORKITEM              releaseWorkItem = requestContext->ReleaseWorkItem;

    requestContext->AudioIsochronousEngine = nullptr;
    requestContext->StreamObject = nullptr;
    requestContext->TransferObject = nullptr;
    requestContext->ReleaseWorkItem = nullptr;
    WdfSpinLockRelease(requestContext->IsochronousRequestSpinLock);

    ASSERT((audioIsochronousEngine != nullptr) && (streamObject != nullptr) && (transferObject != nullptr) && (releaseWorkItem != nullptr));

    if ((audioIsochronousEngine != nullptr) && (streamObject != nullptr) && (transferObject != nullptr))
    {
        resent = audioIsochronousEngine->IsoRequestCompletionRoutine(completionParams, streamObject, transferObject);
    }

    // The references can only be released at PASSIVE_LEVEL, because the last one deletes the objects. After a resend they belong to the new transfer.
    if (!resent && (releaseWorkItem != nullptr) && (audioIsochronousEngine != nullptr) && (streamObject != nullptr) && (transferObject != nullptr))
    {
        PWORK_ITEM_CONTEXT workItemContext = GetWorkItemContext(releaseWorkItem);
        ASSERT(workItemContext != nullptr);

        WdfSpinLockAcquire(workItemContext->SpinLock);
        workItemContext->Counter++;
        workItemContext->TransferObject = transferObject;
        workItemContext->StreamObject = streamObject;
        workItemContext->AudioIsochronousEngine = audioIsochronousEngine;
        WdfSpinLockRelease(workItemContext->SpinLock);
        WdfWorkItemEnqueue(releaseWorkItem);
    }

    return;
}

PAGED_CODE_SEG
_Use_decl_annotations_
void USBAudioAcxDriverEvtFileCleanup(
    WDFOBJECT fileObject
)
{
    NTSTATUS      status = STATUS_SUCCESS;
    PFILE_CONTEXT fileContext = GetFileContext(fileObject);

    PAGED_CODE();

    if ((fileContext != nullptr) && (fileContext->DeviceContext != nullptr) && (WdfFileObjectWdmGetFileObject((WDFFILEOBJECT)fileObject) != nullptr))
    {
        PDEVICE_CONTEXT deviceContext = fileContext->DeviceContext;

        // Keeps the engine alive while it is used here, see USBAudioAcxDriverEvtDeviceReleaseHardware.
        if (deviceContext->Ka6ControlLock != nullptr)
        {
            WdfWaitLockAcquire(deviceContext->Ka6ControlLock, nullptr);
            if (deviceContext->AudioEngine != nullptr)
            {
                status = deviceContext->AudioEngine->FileCleanup((WDFFILEOBJECT)fileObject);
            }
            WdfWaitLockRelease(deviceContext->Ka6ControlLock);
        }
    }
}

