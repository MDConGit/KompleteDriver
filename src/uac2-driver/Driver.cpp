// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// This file contains the driver entry points and callbacks.

#include "Driver.h"
#include "Public.h"
#include "Device.h"
#ifndef __INTELLISENSE__
#include "Driver.tmh"
#endif

//
//  Global variables
//

//
//  Local function prototypes
//
EXTERN_C_START
EVT_WDF_DRIVER_UNLOAD USBAudioAcxDriverEvtDriverUnload; // PASSIVE_LEVEL
EXTERN_C_END

//
//  Assign text sections for each routine.
//

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, USBAudioAcxDriverEvtDriverUnload)
#endif

// Keeps the pageable code in memory. The audio threads run it, and reading it back from disk would be heard.
static PVOID g_Ka6LockedCode = nullptr;

INIT_CODE_SEG
NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT  driverObject,
    _In_ PUNICODE_STRING registryPath
)
{
    WDF_DRIVER_CONFIG     config;
    ACX_DRIVER_CONFIG     acxConfig;
    WDFDRIVER             driver;
    NTSTATUS              status = STATUS_SUCCESS;
    WDF_OBJECT_ATTRIBUTES attributes;

    PAGED_CODE();

    //
    // Initialize WPP Tracing
    //
    WPP_INIT_TRACING(driverObject, registryPath);

    auto exit = wil::scope_exit([&]() {
        if (!NT_SUCCESS(status))
        {
            TraceEvents(TRACE_LEVEL_ERROR, TRACE_DRIVER, "%!FUNC! failed %!STATUS!", status);
            WPP_CLEANUP(driverObject);
        }
    });

    //
    // Register a cleanup callback so that we can call WPP_CLEANUP when
    // the framework driver object is deleted during driver unload.
    //
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);

    WDF_DRIVER_CONFIG_INIT(&config, USBAudioAcxDriverEvtDeviceAdd);
    config.EvtDriverUnload = USBAudioAcxDriverEvtDriverUnload;
    config.DriverPoolTag = DRIVER_POOL_TAG;

    //
    // Create a framework driver object to represent our driver.
    //
    status = WdfDriverCreate(driverObject, registryPath, &attributes, &config, &driver);
    RETURN_NTSTATUS_IF_FAILED(status);

    //
    // Initializing the ACX driver configuration struct which contains size and flags
    // elements.
    //
    ACX_DRIVER_CONFIG_INIT(&acxConfig);

    //
    // The driver calls this DDI in its DriverEntry callback after creating the WDF driver
    // object. ACX uses this call to apply any post driver settings.
    //
    status = AcxDriverInitialize(driver, &acxConfig);
    RETURN_NTSTATUS_IF_FAILED(status);

    // Locks the whole PAGE section, not only this function.
    g_Ka6LockedCode = MmLockPagableCodeSection(reinterpret_cast<PVOID>(USBAudioAcxDriverEvtDriverUnload));

    return status;
}

PAGED_CODE_SEG
_Use_decl_annotations_
VOID USBAudioAcxDriverEvtDriverUnload(
    _In_ WDFDRIVER driver
)
{
    PAGED_CODE();

    if (!driver)
    {
        ASSERT(FALSE);
        return;
    }

    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_DRIVER, "%!FUNC!");

    //
    // Stop WPP tracing before unloading the driver.
    // TraceEvents must not be called after WPP_CLEANUP.
    //
    WPP_CLEANUP(WdfDriverWdmGetDriverObject(driver));

    if (g_Ka6LockedCode != nullptr)
    {
        MmUnlockPagableImageSection(g_Ka6LockedCode);
        g_Ka6LockedCode = nullptr;
    }

    return;
}
