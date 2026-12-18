// An instance's place, where the Sound's notes go: saving, loading, and showing it.
#include "io/Hub.h"

#include "core/Engine.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <string>
#include <utility>

namespace touchingpads {

void Hub::load(int instance, const SavedPlace &place, PresetPtr preset)
{
    if (!valid(instance))
        return;
    Slot &slot = slots_[instance];
    const std::lock_guard lock(textMutex_);
    slot.loaded = place;
    slot.loads = slot.loads + 1;
    slot.preset = std::move(preset);
    slot.presetTurned = false;
    slot.presets = slot.presets + 1;
}

SavedPlace Hub::savedPlace(int instance)
{
    if (!valid(instance))
        return {};
    Slot &slot = slots_[instance];
    const std::lock_guard lock(textMutex_);
    // The Hub thread has not looked at the latest load yet: that is then the latest place.
    return unseen(slot) ? slot.loaded : slot.published;
}

/// Hub thread. Takes over a loaded or turned preset. Applies a loaded place, and keeps looking for its port until it
/// is there. The looking pauses while a destination is known; a learned note does not end it.
void Hub::take(int instance, Engine &engine, Watched &w)
{
    Slot &slot = slots_[instance];
    if (slot.loads != w.loadsSeen || slot.presets != w.presetsSeen) {
        if (const std::unique_lock lock(textMutex_, std::try_to_lock); lock) {  // else at the next wake
            if (slot.loads != w.loadsSeen) {
                w.loadsSeen = slot.loads;
                w.pending = slot.loaded;
                w.applyLoaded = true;
            }
            if (slot.presets != w.presetsSeen) {
                w.presetsSeen = slot.presets;
                w.out.setPreset(slot.preset, slot.presetTurned, nowNs());
                log_.line("instance %d: preset '%s'", instance, slot.preset ? slot.preset->name.c_str() : "");
            }
        }
    }
    const auto find = [&] {
        w.placeScan = link_.scans();
        const int port = w.pending.empty() ? -1 : link_.portByName(w.pending.port);
        if (port >= 0)
            engine.restore(instance, {port, w.pending.channel});
        w.waiting = !w.pending.empty() && port < 0;
        w.textPending = true;
        return port;
    };
    if (w.applyLoaded) {
        w.applyLoaded = false;
        if (find() < 0)
            engine.restore(instance, {});  // the old place is not the project's
    } else if (w.waiting && !engine.destinations().destination(instance).known() && link_.scans() != w.placeScan) {
        // A note that is learned does not end the waiting: it can be withdrawn for 20 ms, and nothing can say in time
        // that it is not. Once it cannot be, the destination only becomes unknown through a new load or a removal,
        // and a new load replaces pending; until then publish() prefers the known destination.
        find();
    }
}

/// Hub thread. Logs a changed destination, and publishes it for the Output knob and the project.
void Hub::report(int instance, const DestinationLearner &learner, Watched &w)
{
    const Destination d = learner.destination(instance);
    const int transpose = learner.transpose(instance);
    const int64_t delay = learner.delayNs(instance), distance = std::llabs(delay);
    const bool moved = d.port != w.destination.port || d.channel != w.destination.channel;
    if (moved || transpose != w.transpose || distance > w.largestDelayNs) {
        w.largestDelayNs = std::max(w.largestDelayNs, distance);
        if (d.known())
            log_.line("instance %d: '%s' ch %d, transpose %d; out note %.2f ms after the host's, at most %.2f ms apart so far",
                      instance, link_.portName(d.port).c_str(), d.channel + 1, transpose,
                      static_cast<double>(delay) / 1e6, static_cast<double>(w.largestDelayNs) / 1e6);
        else
            log_.line("instance %d: destination unclear", instance);
    }
    w.destination = d;
    w.transpose = transpose;
    w.textPending |= moved;
    publish(instance, w);
}

/// Hub thread. Makes the place known to the Output knob and to savedPlace() if it has changed.
void Hub::publish(int instance, Watched &w)
{
    const bool there = !w.destination.known() || link_.isThere(w.destination.port);
    if (there != w.there) {  // its port was unplugged or came back
        w.there = there;
        w.textPending = true;
    }
    if (!w.textPending)
        return;
    SavedPlace place;
    bool connected = false;
    if (w.destination.known()) {
        place = {link_.portName(w.destination.port), w.destination.channel};
        connected = w.there;
    } else if (w.waiting)
        place = w.pending;
    std::string text = place.empty() ? "" : placeText(place, connected);
    if (const std::unique_lock lock(textMutex_, std::try_to_lock); lock) {  // else at the next wake
        Slot &slot = slots_[instance];
        slot.text = std::move(text);
        slot.published = std::move(place);
        slot.publishedLoads = w.loadsSeen;
        w.textPending = false;
    }
}

} // namespace touchingpads
