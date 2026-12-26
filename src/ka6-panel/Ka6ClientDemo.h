// Licensed under the MIT License
// A made-up device for working on the panel's window. Only in KA6_PANEL_DEMO builds, which are never packaged.

#pragma once

#include <windows.h>
#include <string>
#include <winioctl.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include "UAC_User.h"
#include "Ka6_User.h"

class Ka6Client
{
  public:
    HANDLE Handle() const { return INVALID_HANDLE_VALUE; }
    bool IsOpen() const { return m_open; }
    std::wstring DriverVersion() const { return L"1.2.3.4"; }
    void Close() { m_open = false; }
    bool Open() { return m_open = GetEnvironmentVariableW(L"KA6_DEMO_ABSENT", nullptr, 0) == 0; }

    bool Get(KSPROPERTY_KA6, KA6_DEVICE_INFO & v) { v = {0x0110, m_clock, m_fallbacks, 0, 1, 1, 1204, 88, 0, 1}; return true; }
    bool Get(KSPROPERTY_KA6, KA6_OPTIONS & v) { v = m_options; return true; }
    bool Get(KSPROPERTY_KA6, KA6_STREAM_STATS & v) { v = {}; v.FifoUnderrun = ++m_dry; v.DeviceRate = m_rate + 4; return true; }
    bool Get(KSPROPERTY_KA6, KA6_DIRECT_MONITOR & v) { v = m_monitor; return true; }
    bool Set(KSPROPERTY_KA6, KA6_OPTIONS v) { m_options = v; return true; }
    bool Set(KSPROPERTY_KA6, KA6_DIRECT_MONITOR v) { m_monitor = v; return true; }

    using P = KsPropertyUACLowLatencyAudio;
    bool Get(P, UAC_AUDIO_PROPERTY & v) { v = {}; v.SampleRate = m_rate; return true; }
    bool Get(P, ULONG & v) { v = m_buffer; return true; }
    bool Get(P id, LONG & v) { v = (id == P::GetInputLatency) ? 113 : 401; return true; }
    bool Set(P id, ULONG v) { (id == P::ChangeSampleRate ? m_rate : m_buffer) = v; return true; }
    bool Set(P, UAC_SET_CLOCK_SOURCE_CONTEXT v) { if (v.Index == 0) { m_clock = 0; return true; } ++m_fallbacks; SetLastError(ERROR_NOT_READY); return false; } // no signal

  private:
    bool               m_open{false};
    ULONG              m_clock{0}, m_fallbacks{0}, m_rate{48000}, m_buffer{128}, m_dry{0};
    KA6_OPTIONS        m_options{16, 0, 0};
    KA6_DIRECT_MONITOR m_monitor{0, 1, 0};
};
