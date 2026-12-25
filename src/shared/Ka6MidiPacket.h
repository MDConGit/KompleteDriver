// Licensed under the MIT License
// USB MIDI 1.0 event packets to and from a MIDI byte stream. No Windows dependencies, so it can be tested in user mode.

#pragma once

// Turns a MIDI byte stream into 4-byte USB MIDI packets on cable 0. Copyable, so a caller can go back to an earlier state.
class Ka6MidiEncoder
{
  public:
    // Writes one packet and returns true when this byte completes one.
    bool Put(unsigned char byte, unsigned char (&packet)[4])
    {
        if (byte >= 0xf8) // real-time messages may appear anywhere, even inside another message
        {
            return Emit(packet, 0x0f, byte, 0, 0);
        }
        if (byte >= 0x80)
        {
            return PutStatus(byte, packet);
        }
        if (m_inSysEx)
        {
            m_data[m_count++] = byte;
            if (m_count == 3)
            {
                m_count = 0;
                return Emit(packet, 0x04, m_data[0], m_data[1], m_data[2]);
            }
            return false;
        }
        if (m_status == 0) // data without a status byte
        {
            return false;
        }
        m_data[m_count++] = byte;
        if (m_count < DataLength(m_status))
        {
            return false;
        }

        const unsigned char status = m_status;
        const unsigned char second = (m_count == 2) ? m_data[1] : 0;
        m_count = 0;
        if (status >= 0xf0)
        {
            m_status = 0; // system common messages have no running status
            return Emit(packet, (status == 0xf2) ? 0x03 : 0x02, status, m_data[0], second);
        }
        return Emit(packet, status >> 4, status, m_data[0], second);
    }

  private:
    static unsigned DataLength(unsigned char status)
    {
        if (status >= 0xf0)
        {
            return (status == 0xf2) ? 2 : 1;
        }
        return ((status & 0xe0) == 0xc0) ? 1 : 2; // program change and channel pressure have one
    }

    static bool Emit(unsigned char (&packet)[4], unsigned code, unsigned char a, unsigned char b, unsigned char c)
    {
        packet[0] = static_cast<unsigned char>(code);
        packet[1] = a;
        packet[2] = b;
        packet[3] = c;
        return true;
    }

    bool PutStatus(unsigned char byte, unsigned char (&packet)[4])
    {
        if (byte == 0xf7)
        {
            const bool wasInSysEx = m_inSysEx;
            const unsigned count = m_count;
            m_inSysEx = false;
            m_status = 0;
            m_count = 0;
            if (!wasInSysEx)
            {
                return false;
            }
            switch (count)
            {
            case 0:
                return Emit(packet, 0x05, byte, 0, 0);
            case 1:
                return Emit(packet, 0x06, m_data[0], byte, 0);
            default:
                return Emit(packet, 0x07, m_data[0], m_data[1], byte);
            }
        }

        // Any other status byte ends an unfinished message.
        m_inSysEx = false;
        m_status = 0;
        m_count = 0;
        switch (byte)
        {
        case 0xf0:
            m_inSysEx = true;
            m_data[0] = byte;
            m_count = 1;
            return false;
        case 0xf4: // undefined
        case 0xf5:
            return false;
        case 0xf6: // tune request, no data
            return Emit(packet, 0x05, byte, 0, 0);
        default:
            m_status = byte;
            return false;
        }
    }

    unsigned char m_status{0};
    unsigned char m_data[3]{};
    unsigned      m_count{0};
    bool          m_inSysEx{false};
};

// Number of MIDI bytes in a packet, at packet[1] onwards. 0 for reserved or empty packets.
inline unsigned Ka6MidiPacketLength(const unsigned char * packet)
{
    static const unsigned char lengths[16] = {0, 0, 2, 3, 3, 1, 2, 3, 3, 3, 3, 3, 2, 2, 3, 1};
    return lengths[packet[0] & 0x0f];
}
