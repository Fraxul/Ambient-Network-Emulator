#pragma once

// Checks the FLEX/Ambient encoders against the test vectors in docs/FLEX_generator_spec.md
// (which were validated on the emulated Flurry firmware). Portable: runs at boot on the ESP32
// and in the host test program. Returns true if every check passed.
bool runSelfTest();
