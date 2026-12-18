// Gives each MIDI port a number that stays the same while the process lives, even if a USB device is
// unplugged and comes back with another ALSA address. Ports are recognised by name. No ALSA in here.
#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace touchingpads {

struct PortAddress {
    int client, port;
    bool operator==(const PortAddress &) const = default;
};

class PortTable {
public:
    struct Found {
        PortAddress address;
        std::string name;
    };
    struct Change {
        int port;
        bool present;
    };

    /// Takes the ports that exist now; returns what came and went.
    std::vector<Change> update(const std::vector<Found> &found)
    {
        std::vector<Change> changes;
        for (size_t i = 0; i < entries_.size(); ++i) {
            Entry &e = entries_[i];
            const bool still = e.address && std::any_of(found.begin(), found.end(), [&](const Found &f) {
                return f.address == *e.address && f.name == e.name;
            });
            if (e.address && !still) {
                e.address.reset();
                changes.push_back({static_cast<int>(i), false});
            }
        }
        for (const Found &f : found) {
            if (byAddress(f.address) >= 0)
                continue;
            int same = 0;
            auto entry = entries_.begin();
            for (; entry != entries_.end(); ++entry)
                if (entry->name == f.name) {
                    if (!entry->address)
                        break;
                    ++same;
                }
            if (entry == entries_.end())
                entry = entries_.insert(entry, {f.name, same ? f.name + " #" + std::to_string(same + 1) : f.name, {}});
            entry->address = f.address;
            changes.push_back({static_cast<int>(entry - entries_.begin()), true});
        }
        return changes;
    }

    /// -1 if there is no such port now.
    int byName(const std::string &shown) const
    {
        return find([&](const Entry &e) { return e.address && e.shown == shown; });
    }
    int byAddress(PortAddress address) const
    {
        return find([&](const Entry &e) { return e.address == address; });
    }

    /// Empty while the port is gone.
    std::optional<PortAddress> address(int port) const
    {
        return valid(port) ? entries_[static_cast<size_t>(port)].address : std::nullopt;
    }
    std::string name(int port) const { return valid(port) ? entries_[static_cast<size_t>(port)].shown : ""; }

private:
    struct Entry {
        std::string name;   // as ALSA gives it
        std::string shown;  // with "#2" for the second port of that name
        std::optional<PortAddress> address;
    };
    bool valid(int port) const { return port >= 0 && static_cast<size_t>(port) < entries_.size(); }
    template <class F>
    int find(F matches) const
    {
        const auto i = std::find_if(entries_.begin(), entries_.end(), matches);
        return i == entries_.end() ? -1 : static_cast<int>(i - entries_.begin());
    }

    std::vector<Entry> entries_;  // never shrinks: the index is the port number
};

} // namespace touchingpads
