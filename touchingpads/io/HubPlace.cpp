// The Hub's part of saving and loading an instance's place: where the Sound's notes go.
#include "io/Hub.h"

#include "core/Engine.h"

#include <mutex>
#include <string>
#include <utility>

namespace touchingpads {

void Hub::loadPlace(int instance, const SavedPlace &place)
{
    if (!valid(instance))
        return;
    Slot &slot = slots_[instance];
    const std::lock_guard lock(textMutex_);
    slot.loaded = place;
    slot.loads = slot.loads + 1;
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

/// Hub thread. Applies a loaded place, and keeps looking for its port until it is there or a note has been learned.
void Hub::takePlace(int instance, Engine &engine, Watched &w)
{
    Slot &slot = slots_[instance];
    if (slot.loads != w.loadsSeen) {
        if (const std::unique_lock lock(textMutex_, std::try_to_lock); lock) {  // else at the next wake
            w.loadsSeen = slot.loads;
            w.pending = slot.loaded;
            w.applyLoaded = true;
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
