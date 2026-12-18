#include "io/MidiLink.h"

#include "io/Log.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <poll.h>
#include <thread>
#include <utility>

namespace touchingpads {

namespace {

constexpr const char *kMaschineClient = "Maschine 3";
constexpr int kMaxEventsPerPoll = 1000;  // so that a flood cannot hold up the Hub thread

/// Ports and connections that come, go or change.
constexpr std::array kAnnouncements{
    SND_SEQ_EVENT_CLIENT_START, SND_SEQ_EVENT_CLIENT_EXIT, SND_SEQ_EVENT_CLIENT_CHANGE,
    SND_SEQ_EVENT_PORT_START, SND_SEQ_EVENT_PORT_EXIT, SND_SEQ_EVENT_PORT_CHANGE,
    SND_SEQ_EVENT_PORT_SUBSCRIBED, SND_SEQ_EVENT_PORT_UNSUBSCRIBED};

bool has(unsigned caps, unsigned wanted) { return (caps & wanted) == wanted; }

/// The hardware port that one of Maschine's ports is connected to, as a port number; -1 if none.
/// Programs that listen in, this plug-in included, are not in the table of hardware ports.
int targetOf(snd_seq_t *seq, PortAddress source, const PortTable &ports)
{
    snd_seq_query_subscribe_t *query;
    snd_seq_query_subscribe_alloca(&query);
    const snd_seq_addr_t root{static_cast<unsigned char>(source.client), static_cast<unsigned char>(source.port)};
    snd_seq_query_subscribe_set_root(query, &root);
    snd_seq_query_subscribe_set_type(query, SND_SEQ_QUERY_SUBS_READ);
    for (int i = 0;; ++i) {
        snd_seq_query_subscribe_set_index(query, i);
        if (snd_seq_query_port_subscribers(seq, query) < 0)
            return -1;
        const snd_seq_addr_t *to = snd_seq_query_subscribe_get_addr(query);
        const int port = ports.byAddress({to->client, to->port});
        if (port >= 0)
            return port;
    }
}

std::string announcementText(const snd_seq_event_t &event)
{
    const auto text = [](const snd_seq_addr_t &a) { return std::to_string(a.client) + ":" + std::to_string(a.port); };
    const auto link = [&] { return text(event.data.connect.sender) + " to " + text(event.data.connect.dest); };
    switch (event.type) {
    case SND_SEQ_EVENT_CLIENT_START: return "client " + std::to_string(event.data.addr.client) + " is new";
    case SND_SEQ_EVENT_CLIENT_EXIT: return "client " + std::to_string(event.data.addr.client) + " is gone";
    case SND_SEQ_EVENT_CLIENT_CHANGE: return "client " + std::to_string(event.data.addr.client) + " has changed";
    case SND_SEQ_EVENT_PORT_START: return "port " + text(event.data.addr) + " is new";
    case SND_SEQ_EVENT_PORT_EXIT: return "port " + text(event.data.addr) + " is gone";
    case SND_SEQ_EVENT_PORT_CHANGE: return "port " + text(event.data.addr) + " has changed";
    case SND_SEQ_EVENT_PORT_SUBSCRIBED: return link() + ": connected";
    case SND_SEQ_EVENT_PORT_UNSUBSCRIBED: return link() + ": disconnected";
    default: return "type " + std::to_string(event.type);
    }
}

} // namespace

bool MidiLink::open()
{
    if (const int error = snd_seq_open(&seq_, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK); error < 0) {
        seq_ = nullptr;
        log_.urgent("ALSA sequencer: cannot open: %s", snd_strerror(error));
        return false;
    }
    snd_seq_set_client_name(seq_, "TouchingPads");
    // Not for others to connect to: Maschine must not list these as MIDI ports.
    in_ = snd_seq_create_simple_port(seq_, "listen", SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_NO_EXPORT,
                                     SND_SEQ_PORT_TYPE_APPLICATION);
    out_ = snd_seq_create_simple_port(seq_, "send", SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_NO_EXPORT,
                                      SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (in_ < 0 || out_ < 0) {
        log_.urgent("ALSA sequencer: cannot create ports");
        close();
        return false;
    }
    // The kernel keeps all other events from us: the MIDI clock, for example, would wake the thread all the time.
    const auto letThrough = [this](int type) {
        if (const int error = snd_seq_set_client_event_filter(seq_, type); error < 0)
            log_.urgent("ALSA sequencer: event filter for type %d: %s", type, snd_strerror(error));
    };
    letThrough(SND_SEQ_EVENT_NOTEON);
    letThrough(SND_SEQ_EVENT_NOTEOFF);
    for (const int type : kAnnouncements)
        letThrough(type);
    const int error = snd_seq_connect_from(seq_, in_, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE);
    log_.line("ALSA sequencer: open as client %d, announcements: %s", snd_seq_client_id(seq_),
              error < 0 ? snd_strerror(error) : "OK");
    sources_.clear();
    noteOns_.clear();
    maschine_ = {};
    failing_.clear();
    inputFailed_ = false;
    rescan();
    if (sources_.empty())
        log_.line("no MIDI output of '%s' yet", kMaschineClient);
    return true;
}

void MidiLink::close()
{
    if (seq_)
        snd_seq_close(seq_);  // takes our ports and subscriptions with it
    seq_ = nullptr;
}

void MidiLink::wait(int timeoutMs)
{
    std::array<pollfd, 4> fds{};
    const int n = seq_ ? snd_seq_poll_descriptors(seq_, fds.data(), fds.size(), POLLIN) : 0;
    const bool broken = n <= 0 || (::poll(fds.data(), static_cast<nfds_t>(n), timeoutMs) > 0
                                   && std::any_of(fds.begin(), fds.begin() + n, [](const pollfd &f) {
                                          return (f.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0;
                                      }));
    if (broken)  // poll would return at once, again and again
        std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs));
}

void MidiLink::poll(std::vector<OutNote> &out, int64_t now)
{
    if (!seq_)
        return;
    for (int i = 0; i < kMaxEventsPerPoll; ++i) {
        snd_seq_event_t *event = nullptr;
        const int result = snd_seq_event_input(seq_, &event);
        if (result == -ENOSPC) {  // events were lost, perhaps an announcement
            log_.line("ALSA sequencer: input overrun");
            rescanWanted_ = true;
            continue;
        }
        if (result < 0 && result != -EAGAIN && !std::exchange(inputFailed_, true))
            log_.urgent("ALSA sequencer: cannot read: %s", snd_strerror(result));
        if (result < 0 || !event)
            break;
        if (std::find(kAnnouncements.begin(), kAnnouncements.end(), event->type) != kAnnouncements.end()) {
            rescanWanted_ = true;
            if (where_ == Where::Outside)
                log_.line("announcement: %s", announcementText(*event).c_str());
        }
        if (event->type != SND_SEQ_EVENT_NOTEON && event->type != SND_SEQ_EVENT_NOTEOFF)
            continue;
        if (rescanWanted_)  // the note may already use the new connection
            rescan();
        const PortAddress from{event->source.client, event->source.port};
        const bool on = event->type == SND_SEQ_EVENT_NOTEON && event->data.note.velocity > 0;
        if (on)
            countNoteOn(from);
        const auto source = std::find_if(sources_.begin(), sources_.end(), [&](const Source &s) { return s.address == from; });
        if (source == sources_.end() || source->target < 0)
            continue;
        const snd_seq_ev_note_t &note = event->data.note;
        out.push_back({now, source->target, static_cast<uint8_t>(note.channel & 15), on, note.note, note.velocity});
    }
    if (rescanWanted_)
        rescan();
}

void MidiLink::countNoteOn(PortAddress from)
{
    const auto known = std::find_if(noteOns_.begin(), noteOns_.end(), [&](const NoteOns &n) { return n.from == from; });
    if (known != noteOns_.end())
        ++known->count;
    else
        noteOns_.push_back({from, 1});
}

bool MidiLink::send(const MidiMsg &message)
{
    if (!seq_ || message.port < 0)
        return false;
    const auto port = static_cast<size_t>(message.port);
    if (port >= failing_.size())
        failing_.resize(port + 1);
    const auto failed = [&](const char *why) {
        if (!failing_[port])
            log_.urgent("cannot send to '%s': %s", ports_.name(message.port).c_str(), why);
        failing_[port] = true;
        return false;
    };
    const auto target = ports_.address(message.port);
    if (!target)
        return failed("the port is gone");
    snd_seq_event_t event;
    snd_seq_ev_clear(&event);
    snd_seq_ev_set_source(&event, static_cast<unsigned char>(out_));
    snd_seq_ev_set_dest(&event, static_cast<unsigned char>(target->client), static_cast<unsigned char>(target->port));
    snd_seq_ev_set_direct(&event);
    const unsigned char channel = message.status & 15;
    switch (message.status & 0xF0) {
    case 0xA0: snd_seq_ev_set_keypress(&event, channel, message.d1, message.d2); break;
    case 0xB0: snd_seq_ev_set_controller(&event, channel, message.d1, message.d2); break;
    case 0xC0: snd_seq_ev_set_pgmchange(&event, channel, message.d1); break;
    case 0xD0: snd_seq_ev_set_chanpress(&event, channel, message.d1); break;
    default: return false;  // notes and pitch bend are Maschine's to send
    }
    if (const int error = snd_seq_event_output_direct(seq_, &event); error < 0)
        return failed(snd_strerror(error));
    if (failing_[port])
        log_.line("sending to '%s' works again", ports_.name(message.port).c_str());
    failing_[port] = false;
    return true;
}

bool MidiLink::isThere(int port) const { return seq_ && ports_.address(port).has_value(); }
int MidiLink::portByName(const std::string &name) { return ports_.byName(name); }
std::string MidiLink::portName(int port) const { return ports_.name(port); }

/// Looks at all ports again. Subscribing causes announcements itself, but only the first time.
void MidiLink::rescan()
{
    rescanWanted_ = false;
    ++scans_;
    std::vector<PortTable::Found> hardware;
    std::vector<ProgramPort> programs;
    snd_seq_client_info_t *client;
    snd_seq_port_info_t *port;
    snd_seq_client_info_alloca(&client);
    snd_seq_port_info_alloca(&port);
    snd_seq_client_info_set_client(client, -1);
    while (snd_seq_query_next_client(seq_, client) >= 0) {
        const int id = snd_seq_client_info_get_client(client);
        if (id == SND_SEQ_CLIENT_SYSTEM || id == snd_seq_client_id(seq_))
            continue;
        const bool isHardware = snd_seq_client_info_get_type(client) == SND_SEQ_KERNEL_CLIENT;
        const bool ours = !isHardware && where_ == Where::Inside && isOurThread(snd_seq_client_info_get_pid(client));
        snd_seq_port_info_set_client(port, id);
        snd_seq_port_info_set_port(port, -1);
        while (snd_seq_query_next_port(seq_, port) >= 0) {
            const PortAddress address{id, snd_seq_port_info_get_port(port)};
            const unsigned caps = snd_seq_port_info_get_capability(port);
            if (isHardware && has(caps, SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE))
                hardware.push_back({address, snd_seq_port_info_get_name(port)});
            if (!isHardware && has(caps, SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ))
                programs.push_back({address, snd_seq_client_info_get_name(client), ours});
        }
    }
    for (const PortTable::Change &c : ports_.update(hardware))
        log_.line("port %d '%s' %s", c.port, ports_.name(c.port).c_str(), c.present ? "is there" : "is gone");

    MaschinePorts maschine = findMaschine(programs, kMaschineClient);
    if (maschine != maschine_ && !maschine.ports.empty())
        log_.line("Maschine's MIDI output is client %d '%s' with %zu ports, found by its %s", maschine.ports[0].client,
                  maschine.client.c_str(), maschine.ports.size(), maschine.byProcess ? "process id" : "name");
    maschine_ = std::move(maschine);

    std::vector<Source> sources;
    for (const PortAddress &address : maschine_.ports) {
        const int error = snd_seq_connect_from(seq_, in_, address.client, address.port);
        if (error < 0 && error != -EBUSY) {  // busy: already subscribed
            log_.urgent("cannot listen to Maschine's port %d:%d: %s", address.client, address.port, snd_strerror(error));
            continue;
        }
        const Source source{address, targetOf(seq_, address, ports_)};
        if (std::find(sources_.begin(), sources_.end(), source) == sources_.end())
            log_.line("Maschine's port %d:%d goes to %s", address.client, address.port,
                      source.target < 0 ? "no hardware port" : ("'" + ports_.name(source.target) + "'").c_str());
        sources.push_back(source);
    }
    sources_ = std::move(sources);
}

} // namespace touchingpads
