// Reads the pads' pressure from inside Maschine, which does not pass it to plug-ins.
//
// Maschine reads its panel through libusb, and libusb collects every finished transfer with
// ioctl(fd, USBDEVFS_REAPURB...). It finds ioctl through one pointer in its own table (its GOT). Between
// start and stop, that pointer leads to a function here, which calls the real ioctl and then copies pad
// reports into a queue. Nothing is changed, held back or sent.
//
//   Maschine's USB thread --(lock-free queue)--> the thread that calls pop
#pragma once

#include "core/PadReport.h"

#include <array>
#include <cstdint>
#include <string>

namespace touchingpads {

/// Use one per process. All calls from one thread at a time, and never from the audio thread: start and
/// stop look through the loaded libraries and change the protection of a memory page.
class PadSource {
public:
    PadSource() = default;
    PadSource(const PadSource &) = delete;
    PadSource &operator=(const PadSource &) = delete;
    ~PadSource() { stop(); }

    /// False if anything is not exactly as expected; libusb is then untouched and why holds the reason.
    /// The first success keeps this library loaded until the process ends, because a USB thread may be
    /// inside it at any time.
    bool start(std::string &why);
    void stop();

    /// Next event, oldest first; false if there is none. Also after stop, for what came before it.
    bool pop(PadEvent &event);
    /// How many reports pop has taken from the queue since start.
    uint64_t taken() const { return taken_; }

    /// Reports lost since start because the queue was full.
    uint32_t dropped() const;

    /// Still true after stop if libusb's pointer could not be put back. The function here then only
    /// passes calls on, and the next start uses it again.
    bool hooked() const { return hooked_; }

    /// The page with libusb's pointer could not be made read-only again. Pads work all the same.
    bool leftWritable() const { return leftWritable_; }

private:
    bool hook(void **slot, std::string &why);

    void *libusb_ = nullptr;  // a reference, so that slot_ stays valid; null when stopped
    void **slot_ = nullptr;
    int slotProtection_ = 0;
    bool hooked_ = false, leftWritable_ = false;
    std::array<PadEvent, kMaxPadEvents> events_{};  // of the last report taken from the queue
    int count_ = 0, next_ = 0;
    uint64_t taken_ = 0;
};

} // namespace touchingpads
