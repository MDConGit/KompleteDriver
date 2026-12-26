# KompleteDriver

An unofficial Windows 11 (x64) driver for the Native Instruments Komplete Audio 6 Mk1 (USB `17CC:1001`), made for short delay. It is an independent project, not made or supported by Native Instruments or Microsoft.

- Low delay in ordinary Windows programs, without ASIO
- An ASIO driver for music programs
- 6 inputs and 6 outputs, 24 bit, at 44.1, 48, 88.2 and 96 kHz
- MIDI in and out, S/PDIF and direct monitoring. MIDI and S/PDIF have not been tested with real signals yet
- A control panel for all settings

## Delay

Measured in and back out through a cable, at 96 kHz on one PC:

| | Round trip |
|---|---|
| ASIO, 16 samples, input path "Realtime", 0.25 ms USB buffer | 1.8 ms |
| ASIO, 16 samples, input path "Earliest", 1 ms USB buffer | 2.54 ms |
| Ordinary Windows audio, "Lowest" setting | 7.0 ms |

About one start in ten is 0.125 ms slower, until the audio is started again.

## State

Early, and tested on one PC with one KA6. The Mk2 has not been tried.

- **Windows will not load it normally.** The driver has no Microsoft signature, so it only loads with driver signature enforcement switched off. There are no ready-made downloads.
- Games with anti-cheat may refuse to run while enforcement is off.
- It is a kernel driver, so a bug can crash Windows. Save your work before trying it.
- The lowest settings leave very little spare time. If you hear clicks, raise the USB buffer in the control panel.
- The input path "Realtime" allows a USB buffer below 1 ms. It takes about one CPU core while an ASIO program is open. It is new. Unplugging during playback has only been tested in software, not by pulling the cable.
- MIDI and S/PDIF are written but have not been tested with real signals.

## Parts

| Folder | What it is |
|---|---|
| `src/uac2-driver` | The audio driver (kernel, KMDF and ACX) |
| `src/uac2-asio` | The ASIO driver |
| `src/ka6-midi` | The MIDI driver |
| `src/ka6-panel` | The control panel, and the helper that keeps Windows' delay low |
| `src/ka6-package` | The INF file and the install scripts |
| `src/shared` | Definitions that several parts use |
| `tools` | Test programs: round trip delay, stress tests, settings and counters |
| `docs/usb-notes.md` | How the KA6 is controlled over USB |

## Building

You need Visual Studio 2026 with "Desktop development with C++", and from its individual components "Windows Driver Kit" and the Spectre-mitigated C++ libraries for x64. Then run `build.cmd`. It builds everything for x64. The first time it downloads the driver kit and SDK (10.0.28000) and the Windows Implementation Library as NuGet packages: about 330 MB to download, 1.5 GB on disk.

The results are in `src/vsfiles/out` and `tools/out`. Nothing is signed or installed. The Steinberg ASIO SDK is not needed: `src/uac2-asio/AsioInterface.h` describes the interface.

`src/ka6-package/install.ps1` installs a finished package. It expects the driver files next to it in `driver`, and the ASIO driver and control panel in `app`. `uninstall.ps1` removes it all again.

## Credits and licence

Based on Microsoft's [low-latency audio driver](https://aka.ms/asio), written by Yamaha Corporation and Microsoft Corporation. Released under the MIT License, see [LICENSE](LICENSE). Keep that file and the copyright lines in the source.

ASIO is a trademark and software of Steinberg Media Technologies GmbH. Komplete Audio is a product of Native Instruments.
