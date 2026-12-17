// How hard a pad is pressed, as a MIDI value.
#pragma once

namespace touchingpads {

/// curve: 0 Soft 3, 1 Soft 2, 2 Soft 1, 3 Linear, 4 Hard 1, 5 Hard 2, 6 Hard 3. raw: 0-4095.
/// start: the part of the range (0-1) that counts as no pressure; the rest is stretched. Returns 0-127.
int applyCurve(int curve, double start, int raw);

} // namespace touchingpads
