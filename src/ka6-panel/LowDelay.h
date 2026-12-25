// Licensed under the MIT License
// Makes Windows' mixer work in its smallest blocks on the Komplete Audio 6 for every program, not only those that ask for it.

#pragma once

// Runs without a window until StopLowDelay is called, by any copy of this program.
int RunLowDelay();

// Whether it starts with Windows, for this user.
bool IsLowDelayOn();
bool SetLowDelay(bool on);

// Windows' own processing of the KA6's inputs (voice clean-up and the like), the same setting as "Audio enhancements" in Windows.
// It adds 25 ms or more in programs that do not ask for unprocessed sound.
bool IsInputProcessingOn();
bool SetInputProcessing(bool on);

// Starts it if it should be running and is not.
void StartLowDelay();
