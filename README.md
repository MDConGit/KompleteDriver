# Komplete Audio 6 driver

A Windows 11 (x64) driver for the Native Instruments Komplete Audio 6 Mk1 (USB `17CC:1001`), made for short delay. It is an independent project, not made or supported by Native Instruments or Microsoft.

- Low delay in ordinary Windows programs, without ASIO
- An ASIO driver for music programs
- 6 inputs and 6 outputs, 24 bit, at 44.1, 48, 88.2 and 96 kHz
- MIDI in and out, S/PDIF and direct monitoring. MIDI and S/PDIF have not been tested with real signals yet
- A control panel for all settings

## Delay

Measured in and back out through a cable, at 96 kHz on one PC:

| | Round trip |
|---|---|
| ASIO, 16 samples | 2.53 ms |
| Ordinary Windows audio, "Lowest" setting | 7.0 ms |

## State

The driver is not signed by Microsoft, so Windows only loads it with driver signature enforcement switched off. Some games with anti-cheat may refuse to run while it is loaded or enforcement is off.

## Parts

| Folder | What it is |
|---|---|
| `src/uac2-driver` | The audio driver (kernel, KMDF and ACX) |
| `src/uac2-asio` | The ASIO driver |
| `src/ka6-midi` | The MIDI driver |
| `src/ka6-panel` | The control panel, and the helper that keeps Windows' delay low |
| `src/ka6-package` | The INF file and the install scripts |
| `src/shared` | Definitions that several parts use |

`build` and `.github` are left over from Microsoft's project and are not used.

## Building

You need Visual Studio 2022 with C++ and the Windows Driver Kit (10.0.26100). Restore the NuGet packages, which are only the Windows Implementation Library, then build `Release` `x64` of:

1. `src/uac2-driver/USBAudioAcxDriver.sln`
2. `src/uac2-asio/USBAsio.sln`
3. `src/ka6-midi/Ka6Midi.vcxproj`
4. `src/ka6-panel/build.cmd`

The results are in `src/vsfiles/out`. The Steinberg ASIO SDK is not needed: `src/uac2-asio/AsioInterface.h` describes the interface.

## Credits and licence

Based on Microsoft's [low-latency audio driver](https://aka.ms/asio), written by Yamaha Corporation and Microsoft Corporation. Released under the MIT License, see [LICENSE](LICENSE). Keep that file and the copyright lines in the source.

ASIO is a trademark and software of Steinberg Media Technologies GmbH. Komplete Audio is a product of Native Instruments.
