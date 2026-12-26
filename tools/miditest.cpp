// Licensed under the MIT License
// Tests for the USB MIDI converter. No device needed.
#include <cstdio>
#include <random>
#include <vector>
#include "Ka6MidiPacket.h"
using Bytes = std::vector<unsigned char>;
static int g_failures = 0;
static Bytes Encode(const Bytes & in) { Ka6MidiEncoder e; Bytes out; unsigned char p[4]; for (auto b : in) if (e.Put(b, p)) out.insert(out.end(), p, p + 4); return out; }
static Bytes Decode(const Bytes & in) { Bytes out; for (size_t i = 0; i + 4 <= in.size(); i += 4) for (unsigned k = 0; k < Ka6MidiPacketLength(&in[i]); ++k) out.push_back(in[i + 1 + k]); return out; }
static void Check(const char * name, const Bytes & got, const Bytes & want)
{
    const bool ok = got == want; printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) { ++g_failures; printf("   got "); for (auto b : got) printf(" %02x", b); printf("\n   want"); for (auto b : want) printf(" %02x", b); printf("\n"); }
}
int main()
{
    Check("note on", Encode({0x90, 60, 100}), {0x09, 0x90, 60, 100});
    Check("program change", Encode({0xc3, 5}), {0x0c, 0xc3, 5, 0});
    Check("channel pressure", Encode({0xd0, 9}), {0x0d, 0xd0, 9, 0});
    Check("pitch bend", Encode({0xe1, 1, 2}), {0x0e, 0xe1, 1, 2});
    Check("running status", Encode({0x90, 60, 100, 61, 0}), {0x09, 0x90, 60, 100, 0x09, 0x90, 61, 0});
    Check("running status, one data byte", Encode({0xc0, 1, 2}), {0x0c, 0xc0, 1, 0, 0x0c, 0xc0, 2, 0});
    Check("clock inside a note", Encode({0x90, 60, 0xf8, 100}), {0x0f, 0xf8, 0, 0, 0x09, 0x90, 60, 100});
    Check("song position", Encode({0xf2, 1, 2}), {0x03, 0xf2, 1, 2});
    Check("song select", Encode({0xf3, 7}), {0x02, 0xf3, 7, 0});
    Check("time code", Encode({0xf1, 0x23}), {0x02, 0xf1, 0x23, 0});
    Check("tune request", Encode({0xf6}), {0x05, 0xf6, 0, 0});
    Check("system common ends running status", Encode({0x90, 60, 100, 0xf3, 7, 61, 1}), {0x09, 0x90, 60, 100, 0x02, 0xf3, 7, 0});
    Check("empty sysex", Encode({0xf0, 0xf7}), {0x06, 0xf0, 0xf7, 0});
    Check("sysex, 3 bytes", Encode({0xf0, 1, 0xf7}), {0x07, 0xf0, 1, 0xf7});
    Check("sysex, 4 bytes", Encode({0xf0, 1, 2, 0xf7}), {0x04, 0xf0, 1, 2, 0x05, 0xf7, 0, 0});
    Check("sysex, 5 bytes", Encode({0xf0, 1, 2, 3, 0xf7}), {0x04, 0xf0, 1, 2, 0x06, 3, 0xf7, 0});
    Check("clock inside sysex", Encode({0xf0, 1, 0xfe, 2, 0xf7}), {0x0f, 0xfe, 0, 0, 0x04, 0xf0, 1, 2, 0x05, 0xf7, 0, 0});
    Check("sysex cut off by a note", Encode({0xf0, 1, 0x90, 60, 1}), {0x09, 0x90, 60, 1});
    Check("stray data and end byte", Encode({1, 2, 0xf7, 3}), {});
    Check("reserved packets are empty", Decode({0x00, 1, 2, 3, 0x01, 1, 2, 3}), {});
    // Whole messages with full status bytes must survive a round trip, whatever they are and however writes are split.
    std::mt19937 rng(6); auto R = [&](int n) { return (int)(rng() % n); }; bool ok = true;
    for (int run = 0; run < 2000 && ok; ++run)
    {
        Bytes in;
        for (int m = R(20) + 1; m > 0; --m)
        {
            const int kind = R(10);
            if (kind < 7) { const int s = 0x80 + kind * 16 + R(16); in.push_back((unsigned char)s); in.push_back((unsigned char)R(128)); if ((s & 0xe0) != 0xc0) in.push_back((unsigned char)R(128)); }
            else if (kind == 7) { in.push_back(0xf0); for (int k = R(300); k > 0; --k) in.push_back((unsigned char)R(128)); in.push_back(0xf7); }
            else if (kind == 8) in.push_back((unsigned char)(0xf8 + R(8)));
            else { in.push_back(0xf2); in.push_back((unsigned char)R(128)); in.push_back((unsigned char)R(128)); }
        }
        const Bytes packets = Encode(in);
        ok = Decode(packets) == in && packets.size() <= in.size() * 4;
    }
    printf("%s  2000 random streams survive a round trip\n", ok ? "PASS" : "FAIL"); if (!ok) ++g_failures;
    printf("%d failure(s)\n", g_failures); return g_failures;
}
