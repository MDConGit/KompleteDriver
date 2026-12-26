// Copyright (c) Microsoft Corporation.
// Copyright (c) Yamaha Corporation.
// Licensed under the MIT License
// ============================================================================
// This is part of the Microsoft Low-Latency Audio driver project.
// Further information: https://aka.ms/asio
// ============================================================================

// Contains structure definitions and function prototypes private to
// the driver.
//
// Implemented with reference to Windows-driver-samples/audio/Acx/Samples/Common/Private.h

#ifndef _PRIVATE_H_
#define _PRIVATE_H_

#include <wdm.h>
#include <windef.h>

#pragma warning(push)
#pragma warning(disable : 28157)
#pragma warning(disable : 28158)
#pragma warning(disable : 28167)
#include <wil/resource.h>
#pragma warning(pop)
#include <mmsystem.h>
#include <ks.h>
#include <ksmedia.h>
#include "NewDelete.h"

#define DEFAULT_PRODUCT_NAME L"USBAudio2-ACX"

/* make prototypes usable from C++ */
#ifdef __cplusplus
EXTERN_C_START
#endif

#include <initguid.h>
#include <ntddk.h>
#include <ntstrsafe.h>
#include <ntintsafe.h>
#include "Trace.h"

#include <wdf.h>
#include <acx.h>

#ifndef PAGED_CODE_SEG
#define PAGED_CODE_SEG    __declspec(code_seg("PAGE"))
#define INIT_CODE_SEG     __declspec(code_seg("INIT"))
#define NONPAGED_CODE_SEG __declspec(code_seg("NOPAGE"))
#endif

// Diverted from Acx/Samples/AudioCodec/Driver/DriverSettings.h  Start
// Newly generated GUID

// Defining the component ID for the capture circuit. This ID uniquely identifies the circuit instance (vendor specific):
// {71476E6A-CCC7-44BB-9F33-B15CF4AD5628}
DEFINE_GUID(CODEC_CAPTURE_COMPONENT_GUID, 0x71476e6a, 0xccc7, 0x44bb, 0x9f, 0x33, 0xb1, 0x5c, 0xf4, 0xad, 0x56, 0x28);

// Defining the component ID for the render circuit. This ID uniquely identifies the circuit instance (vendor specific):
// {D9C140C2-AB01-4E83-9EAA-06C40F8CABEB}
DEFINE_GUID(CODEC_RENDER_COMPONENT_GUID, 0xd9c140c2, 0xab01, 0x4e83, 0x9e, 0xaa, 0x6, 0xc4, 0xf, 0x8c, 0xab, 0xeb);

// Windows keeps the settings of a sound device under these names. The number was one per interface; the KA6 is always 0.
#define CIRCUITNAMELENGTH             128
#define CAPTURECIRCUITNAME            L"CaptureDevice%03x"
#define CAPTURECIRCUITNAME_SAMPLERATE L"CaptureDevice%03x_%d"
#define RENDERCIRCUITNAME             L"RenderDevice%03x"
#define RENDERCIRCUITNAME_SAMPLERATE  L"RenderDevice%03x_%d"

// USBAudio2-ACX driver tag:
#define DRIVER_TAG         (ULONG)'DaAU'
#define DRIVER_POOL_TAG    (ULONG)'PaAU'

// Diverted from Acx/Samples/AudioCodec/Driver/DriverSettings.h  End

//
// driver prototypes.
//
DRIVER_INITIALIZE DriverEntry;

/////////////////////////////////////////////////////////
//
// Driver wide definitions
//

#ifndef BOOL
typedef int BOOL;
#endif

#ifndef SIZEOF_ARRAY
#define SIZEOF_ARRAY(ar) (sizeof(ar) / sizeof((ar)[0]))
#endif // !defined(SIZEOF_ARRAY)

class AudioIsochronousEngine;

//
// Define stream engine context.
//
class CStreamEngine;

typedef struct _STREAMENGINE_CONTEXT
{
    CStreamEngine * StreamEngine;
} STREAMENGINE_CONTEXT, *PSTREAMENGINE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(STREAMENGINE_CONTEXT, GetStreamEngineContext)

/////////////////////////////////////////////////////////////
// Codec driver definitions
//
typedef struct _CODEC_PIN_CONTEXT
{
    ULONG                    DeviceIndex;      // which stereo pair
    UCHAR                    FirstChannelName; // string index in the device
    AudioIsochronousEngine * AudioIsochronousEngine;
} CODEC_PIN_CONTEXT, *PCODEC_PIN_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CODEC_PIN_CONTEXT, GetCodecPinContext)

// The pins of each stereo pair, in both circuits.
typedef enum
{
    CodecHostPin = 0,
    CodecBridgePin = 1,
    CodecPinCount = 2
} CODEC_PINS;

typedef struct _CODEC_CIRCUIT_CONTEXT
{
    AudioIsochronousEngine * AudioIsochronousEngine;
} CODEC_CIRCUIT_CONTEXT, *PCODEC_CIRCUIT_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CODEC_CIRCUIT_CONTEXT, GetCircuitContext)

__drv_maxIRQL(PASSIVE_LEVEL)
PAGED_CODE_SEG
NTSTATUS Codec_CreateCircuit(
    _In_ bool                     isInput,
    _In_ WDFDEVICE                device,
    _In_ const UNICODE_STRING *   circuitName,
    _In_ AudioIsochronousEngine * audioIsochronousEngine,
    _Out_ ACXCIRCUIT &            circuit
);

/* make internal prototypes usable from C++ */
#ifdef __cplusplus
EXTERN_C_END
#endif

// List of sample rates supported by this driver
extern const ULONG c_SampleRateList[];
extern const ULONG c_SampleRateCount;

#endif // _PRIVATE_H_
