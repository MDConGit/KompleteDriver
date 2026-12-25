// Licensed under the MIT License
// Komplete Audio 6 (Mk1) MIDI port driver. A portcls MIDI miniport with one input and one output, on the child device
// that the audio driver creates. The audio driver owns the USB pipes; see Ka6MidiBus.h.

#include <initguid.h>
#include <portcls.h>
#include <stdunk.h>
#include <ksdebug.h>
#include "Ka6MidiBus.h"
#include "Ka6MidiPacket.h"

#pragma warning(disable : 28204) // SAL differences between the interface macros and portcls.h

static constexpr ULONG c_PoolTag = 'M6aK';
static constexpr ULONG c_RingBytes = 8192; // power of two

enum
{
    PinRender = 0, // from apps
    PinRenderBridge,
    PinCapture, // to apps
    PinCaptureBridge,
    PinCount
};

// ---- filter description

static KSDATARANGE_MUSIC s_StreamRange = {
    {{sizeof(KSDATARANGE_MUSIC), 0, 0, 0, STATICGUIDOF(KSDATAFORMAT_TYPE_MUSIC), STATICGUIDOF(KSDATAFORMAT_SUBTYPE_MIDI), STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)}},
    STATICGUIDOF(KSMUSIC_TECHNOLOGY_PORT),
    0,
    0,
    0xffff
};
static PKSDATARANGE s_StreamRanges[] = {PKSDATARANGE(&s_StreamRange)};

static KSDATARANGE  s_BridgeRange = {{sizeof(KSDATARANGE), 0, 0, 0, STATICGUIDOF(KSDATAFORMAT_TYPE_MUSIC), STATICGUIDOF(KSDATAFORMAT_SUBTYPE_MIDI_BUS), STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)}};
static PKSDATARANGE s_BridgeRanges[] = {&s_BridgeRange};

#define KA6_PIN(instances, ranges, flow, communication, category) \
    {instances, instances, 0, nullptr, {0, nullptr, 0, nullptr, ARRAYSIZE(ranges), ranges, flow, communication, category, nullptr, {0}}}

static PCPIN_DESCRIPTOR s_Pins[] = {
    KA6_PIN(1, s_StreamRanges, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO),
    KA6_PIN(0, s_BridgeRanges, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_MIDI_JACK),
    KA6_PIN(1, s_StreamRanges, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO),
    KA6_PIN(0, s_BridgeRanges, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_MIDI_JACK),
};
static_assert(ARRAYSIZE(s_Pins) == PinCount, "pin table");

static PCCONNECTION_DESCRIPTOR s_Connections[] = {
    {PCFILTER_NODE, PinRender, PCFILTER_NODE, PinRenderBridge},
    {PCFILTER_NODE, PinCaptureBridge, PCFILTER_NODE, PinCapture},
};

static GUID s_Categories[] = {STATICGUIDOF(KSCATEGORY_AUDIO), STATICGUIDOF(KSCATEGORY_RENDER), STATICGUIDOF(KSCATEGORY_CAPTURE)};

static PCFILTER_DESCRIPTOR s_Filter = {
    0,
    nullptr,
    sizeof(PCPIN_DESCRIPTOR),
    ARRAYSIZE(s_Pins),
    s_Pins,
    sizeof(PCNODE_DESCRIPTOR),
    0,
    nullptr,
    ARRAYSIZE(s_Connections),
    s_Connections,
    ARRAYSIZE(s_Categories),
    s_Categories
};

// ---- miniport

class CKa6MidiStream;

class CKa6MidiMiniport : public IMiniportMidi, public CUnknown
{
  public:
    DECLARE_STD_UNKNOWN();
    CKa6MidiMiniport(const KA6_MIDI_BUS_INTERFACE & bus) : CUnknown(nullptr), m_bus(bus) { KeInitializeSpinLock(&m_lock); }
    ~CKa6MidiMiniport();
    IMP_IMiniportMidi;

    NTSTATUS Send(_In_reads_bytes_(length) const UCHAR * packets, _In_ ULONG length) { return m_bus.Send(m_bus.Header.Context, packets, length); }
    void     Detach(_In_ CKa6MidiStream * stream);

  private:
    static KA6_MIDI_RECEIVE    OnReceive;
    static KA6_MIDI_SEND_READY OnSendReady;

    KA6_MIDI_BUS_INTERFACE m_bus;
    PPORTMIDI              m_port{nullptr}; // not counted: the port owns the miniport
    PSERVICEGROUP          m_serviceGroup{nullptr};
    KSPIN_LOCK             m_lock; // the two below
    CKa6MidiStream *       m_capture{nullptr};
    CKa6MidiStream *       m_render{nullptr};
};

class CKa6MidiStream : public IMiniportMidiStream, public CUnknown
{
  public:
    DECLARE_STD_UNKNOWN();
    CKa6MidiStream(CKa6MidiMiniport * miniport, PPORTMIDI port, bool isCapture) : CUnknown(nullptr), m_miniport(miniport), m_port(port), m_isCapture(isCapture)
    {
        m_miniport->AddRef();
        KeInitializeSpinLock(&m_lock);
    }
    ~CKa6MidiStream()
    {
        m_miniport->Detach(this);
        if (m_serviceGroup != nullptr)
        {
            m_serviceGroup->Release();
        }
        m_miniport->Release();
    }
    IMP_IMiniportMidiStream;

    NTSTATUS      CreateServiceGroup() { return PcNewServiceGroup(&m_serviceGroup, nullptr); }
    PSERVICEGROUP ServiceGroup() const { return m_serviceGroup; }
    bool          IsCapture() const { return m_isCapture; }

    _IRQL_requires_(DISPATCH_LEVEL)
    void Receive(_In_reads_bytes_(length) const UCHAR * packets, _In_ ULONG length);
    void Notify() { m_port->Notify(m_serviceGroup); }

  private:
    CKa6MidiMiniport * m_miniport;
    PPORTMIDI          m_port;
    const bool         m_isCapture;
    PSERVICEGROUP      m_serviceGroup{nullptr};
    KSPIN_LOCK         m_lock; // everything below
    KSSTATE            m_state{KSSTATE_STOP};
    Ka6MidiEncoder     m_encoder;
    ULONG              m_read{0};
    ULONG              m_write{0};
    UCHAR              m_ring[c_RingBytes];
};

CKa6MidiMiniport::~CKa6MidiMiniport()
{
    m_bus.SetCallbacks(m_bus.Header.Context, nullptr, nullptr, nullptr);
    if (m_serviceGroup != nullptr)
    {
        m_serviceGroup->Release();
    }
    m_bus.Header.InterfaceDereference(m_bus.Header.Context);
}

STDMETHODIMP_(NTSTATUS)
CKa6MidiMiniport::NonDelegatingQueryInterface(_In_ REFIID iid, _COM_Outptr_ PVOID * object)
{
    if (IsEqualGUIDAligned(iid, IID_IUnknown))
    {
        *object = PVOID(PUNKNOWN(PMINIPORTMIDI(this)));
    }
    else if (IsEqualGUIDAligned(iid, IID_IMiniport))
    {
        *object = PVOID(PMINIPORT(this));
    }
    else if (IsEqualGUIDAligned(iid, IID_IMiniportMidi))
    {
        *object = PVOID(PMINIPORTMIDI(this));
    }
    else
    {
        *object = nullptr;
        return STATUS_INVALID_PARAMETER;
    }
    PUNKNOWN(*object)->AddRef();
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CKa6MidiMiniport::GetDescription(_Out_ PPCFILTER_DESCRIPTOR * description)
{
    *description = &s_Filter;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CKa6MidiMiniport::DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG, PVOID, PULONG)
{
    return STATUS_NOT_IMPLEMENTED; // the port driver's default handling is right for MIDI
}

STDMETHODIMP_(NTSTATUS)
CKa6MidiMiniport::Init(_In_opt_ PUNKNOWN, _In_ PRESOURCELIST, _In_ PPORTMIDI port, _Out_ PSERVICEGROUP * serviceGroup)
{
    *serviceGroup = nullptr;

    NTSTATUS status = PcNewServiceGroup(&m_serviceGroup, nullptr);
    if (!NT_SUCCESS(status))
    {
        return status;
    }
    m_port = port;
    m_port->RegisterServiceGroup(m_serviceGroup);
    m_serviceGroup->AddRef();
    *serviceGroup = m_serviceGroup;

    m_bus.SetCallbacks(m_bus.Header.Context, OnReceive, OnSendReady, this);
    return STATUS_SUCCESS;
}

STDMETHODIMP_(void)
CKa6MidiMiniport::Service()
{
}

STDMETHODIMP_(NTSTATUS)
CKa6MidiMiniport::NewStream(_Out_ PMINIPORTMIDISTREAM * stream, _In_opt_ PUNKNOWN, _In_ POOL_TYPE, _In_ ULONG pin, _In_ BOOLEAN capture, _In_ PKSDATAFORMAT, _Out_ PSERVICEGROUP * serviceGroup)
{
    *stream = nullptr;
    *serviceGroup = nullptr;

    if (pin != static_cast<ULONG>(capture ? PinCapture : PinRender))
    {
        return STATUS_INVALID_PARAMETER;
    }

    CKa6MidiStream * created = new (NonPagedPoolNx, c_PoolTag) CKa6MidiStream(this, m_port, capture != FALSE);
    if (created == nullptr)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    created->AddRef();

    NTSTATUS status = created->CreateServiceGroup();
    if (NT_SUCCESS(status))
    {
        KIRQL             irql;
        CKa6MidiStream *& slot = capture ? m_capture : m_render;

        KeAcquireSpinLock(&m_lock, &irql);
        if (slot != nullptr)
        {
            status = STATUS_DEVICE_BUSY;
        }
        else
        {
            slot = created;
        }
        KeReleaseSpinLock(&m_lock, irql);
    }
    if (!NT_SUCCESS(status))
    {
        created->Release();
        return status;
    }

    *stream = created;
    *serviceGroup = created->ServiceGroup();
    (*serviceGroup)->AddRef();
    return STATUS_SUCCESS;
}

void CKa6MidiMiniport::Detach(_In_ CKa6MidiStream * stream)
{
    KIRQL irql;

    // The callbacks use a stream only while they hold this lock.
    KeAcquireSpinLock(&m_lock, &irql);
    if (m_capture == stream)
    {
        m_capture = nullptr;
    }
    if (m_render == stream)
    {
        m_render = nullptr;
    }
    KeReleaseSpinLock(&m_lock, irql);
}

_Use_decl_annotations_
VOID CKa6MidiMiniport::OnReceive(PVOID context, const UCHAR * packets, ULONG length)
{
    CKa6MidiMiniport * self = static_cast<CKa6MidiMiniport *>(context);

    KeAcquireSpinLockAtDpcLevel(&self->m_lock);
    if (self->m_capture != nullptr)
    {
        self->m_capture->Receive(packets, length);
    }
    KeReleaseSpinLockFromDpcLevel(&self->m_lock);
}

_Use_decl_annotations_
VOID CKa6MidiMiniport::OnSendReady(PVOID context)
{
    CKa6MidiMiniport * self = static_cast<CKa6MidiMiniport *>(context);

    KeAcquireSpinLockAtDpcLevel(&self->m_lock);
    if (self->m_render != nullptr)
    {
        self->m_render->Notify();
    }
    KeReleaseSpinLockFromDpcLevel(&self->m_lock);
}

// ---- stream

STDMETHODIMP_(NTSTATUS)
CKa6MidiStream::NonDelegatingQueryInterface(_In_ REFIID iid, _COM_Outptr_ PVOID * object)
{
    if (IsEqualGUIDAligned(iid, IID_IUnknown))
    {
        *object = PVOID(PUNKNOWN(PMINIPORTMIDISTREAM(this)));
    }
    else if (IsEqualGUIDAligned(iid, IID_IMiniportMidiStream))
    {
        *object = PVOID(PMINIPORTMIDISTREAM(this));
    }
    else
    {
        *object = nullptr;
        return STATUS_INVALID_PARAMETER;
    }
    PUNKNOWN(*object)->AddRef();
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CKa6MidiStream::SetFormat(_In_ PKSDATAFORMAT)
{
    return STATUS_SUCCESS; // there is only one
}

STDMETHODIMP_(NTSTATUS)
CKa6MidiStream::SetState(_In_ KSSTATE state)
{
    KIRQL irql;

    KeAcquireSpinLock(&m_lock, &irql);
    if (state == KSSTATE_STOP)
    {
        m_read = m_write = 0;
        m_encoder = Ka6MidiEncoder();
    }
    m_state = state;
    KeReleaseSpinLock(&m_lock, irql);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
void CKa6MidiStream::Receive(const UCHAR * packets, ULONG length)
{
    bool added = false;

    KeAcquireSpinLockAtDpcLevel(&m_lock);
    if (m_state == KSSTATE_RUN)
    {
        for (ULONG offset = 0; offset + 4 <= length; offset += 4)
        {
            const UCHAR *  packet = packets + offset;
            const unsigned count = ((packet[0] & 0xf0) == 0) ? Ka6MidiPacketLength(packet) : 0; // cable 0 only
            if ((count == 0) || (c_RingBytes - (m_write - m_read) < count))
            {
                continue; // nothing in it, or no app has been reading for a long time
            }
            for (unsigned i = 0; i < count; ++i)
            {
                m_ring[m_write++ % c_RingBytes] = packet[1 + i];
            }
            added = true;
        }
    }
    KeReleaseSpinLockFromDpcLevel(&m_lock);

    if (added)
    {
        Notify();
    }
}

STDMETHODIMP_(NTSTATUS)
CKa6MidiStream::Read(_Out_writes_bytes_(length) PVOID buffer, _In_ ULONG length, _Out_ PULONG bytesRead)
{
    KIRQL irql;
    ULONG count = 0;

    *bytesRead = 0;
    if (!m_isCapture)
    {
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    KeAcquireSpinLock(&m_lock, &irql);
    while ((count < length) && (m_read != m_write))
    {
        static_cast<UCHAR *>(buffer)[count++] = m_ring[m_read++ % c_RingBytes];
    }
    KeReleaseSpinLock(&m_lock, irql);
    *bytesRead = count;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CKa6MidiStream::Write(_In_reads_bytes_(length) PVOID buffer, _In_ ULONG length, _Out_ PULONG bytesWritten)
{
    // Each byte completes at most one packet. The port wants partial writes in multiples of four bytes.
    constexpr ULONG chunkBytes = KA6_MIDI_MAX_SEND / 4;
    static_assert((chunkBytes % 4) == 0, "partial writes");

    const UCHAR * bytes = static_cast<const UCHAR *>(buffer);
    KIRQL         irql;
    NTSTATUS      status = STATUS_SUCCESS;

    *bytesWritten = 0;
    if (m_isCapture)
    {
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    KeAcquireSpinLock(&m_lock, &irql);
    while (*bytesWritten < length)
    {
        UCHAR          packets[KA6_MIDI_MAX_SEND];
        ULONG          packetBytes = 0;
        Ka6MidiEncoder encoder = m_encoder;
        const ULONG    count = min(chunkBytes, length - *bytesWritten);

        for (ULONG i = 0; i < count; ++i)
        {
            UCHAR packet[4];
            if (encoder.Put(bytes[*bytesWritten + i], packet))
            {
                RtlCopyMemory(packets + packetBytes, packet, sizeof(packet));
                packetBytes += sizeof(packet);
            }
        }
        if (packetBytes != 0)
        {
            status = m_miniport->Send(packets, packetBytes);
            if (status == STATUS_DEVICE_BUSY)
            {
                status = STATUS_SUCCESS; // the rest is asked for again after OnSendReady
                break;
            }
            if (!NT_SUCCESS(status))
            {
                status = STATUS_IO_DEVICE_ERROR;
                break;
            }
        }
        m_encoder = encoder;
        *bytesWritten += count;
    }
    KeReleaseSpinLock(&m_lock, irql);
    return status;
}

// ---- adapter

static NTSTATUS QueryBus(_In_ PDEVICE_OBJECT target, _Out_ KA6_MIDI_BUS_INTERFACE * bus)
{
    KEVENT          event;
    IO_STATUS_BLOCK ioStatus{};

    PAGED_CODE();

    RtlZeroMemory(bus, sizeof(*bus));
    KeInitializeEvent(&event, NotificationEvent, FALSE);

    PIRP     irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, target, nullptr, 0, nullptr, &event, &ioStatus);
    NTSTATUS status = STATUS_INSUFFICIENT_RESOURCES;
    if (irp != nullptr)
    {
        irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
        irp->IoStatus.Information = 0;
        PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
        stack->MinorFunction = IRP_MN_QUERY_INTERFACE;
        stack->Parameters.QueryInterface.InterfaceType = &GUID_KA6_MIDI_BUS_INTERFACE;
        stack->Parameters.QueryInterface.Size = sizeof(*bus);
        stack->Parameters.QueryInterface.Version = KA6_MIDI_BUS_VERSION;
        stack->Parameters.QueryInterface.Interface = &bus->Header;
        stack->Parameters.QueryInterface.InterfaceSpecificData = nullptr;

        status = IoCallDriver(target, irp);
        if (status == STATUS_PENDING)
        {
            KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, nullptr);
            status = ioStatus.Status;
        }
    }
    return status;
}

static NTSTATUS StartDevice(_In_ PDEVICE_OBJECT deviceObject, _In_ PIRP irp, _In_ PRESOURCELIST resources)
{
    KA6_MIDI_BUS_INTERFACE bus{};
    PPORT                  port = nullptr;

    PAGED_CODE();

    // Ask the child device itself. This device is still starting, so the request must not go through it.
    PDEVICE_OBJECT physicalDevice = nullptr;
    NTSTATUS       status = PcGetPhysicalDeviceObject(deviceObject, &physicalDevice);
    if (NT_SUCCESS(status))
    {
        status = QueryBus(physicalDevice, &bus);
    }
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    CKa6MidiMiniport * miniport = new (NonPagedPoolNx, c_PoolTag) CKa6MidiMiniport(bus);
    if (miniport == nullptr)
    {
        bus.Header.InterfaceDereference(bus.Header.Context);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    miniport->AddRef();

    status = PcNewPort(&port, CLSID_PortMidi);
    if (NT_SUCCESS(status))
    {
        status = port->Init(deviceObject, irp, PUNKNOWN(PMINIPORTMIDI(miniport)), nullptr, resources);
        if (NT_SUCCESS(status))
        {
            status = PcRegisterSubdevice(deviceObject, const_cast<PWSTR>(L"MIDI"), port);
        }
        port->Release();
    }
    miniport->Release();
    return status;
}

static NTSTATUS AddDevice(_In_ PDRIVER_OBJECT driverObject, _In_ PDEVICE_OBJECT physicalDeviceObject)
{
    PAGED_CODE();
    return PcAddAdapterDevice(driverObject, physicalDeviceObject, StartDevice, 1, 0);
}

extern "C" DRIVER_INITIALIZE DriverEntry;

_Use_decl_annotations_
extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT driverObject, PUNICODE_STRING registryPath)
{
    return PcInitializeAdapterDriver(driverObject, registryPath, AddDevice);
}
