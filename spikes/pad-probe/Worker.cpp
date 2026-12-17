// THROWAWAY SPIKE. See Worker.h.
#include "Worker.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fstream>
#include <pthread.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace probe {

namespace {

constexpr int64_t kMs = 1'000'000;
constexpr int64_t kPressureIntervalNs = 5 * kMs;   // at most 200 updates/s per note: DIN fits ~1000 messages/s
constexpr int64_t kPortSettleNs = 400 * kMs;       // connect once the knob has stopped
constexpr size_t kMaxLogBytes = 20u * 1024 * 1024;

int to7bit(float v) { return std::clamp(static_cast<int>(std::lround(v * 127.f)), 0, 127); }

std::string logDirectory()
{
    if (const char *dir = getenv("PADPROBE_LOG_DIR"))
        return dir;
    // The SD card, so that the log can be read in a PC without SSH.
    const std::string card = "/run/media/mmcblk0p1";
    if (access(card.c_str(), W_OK) == 0) {
        const std::string dir = card + "/PadProbe";
        mkdir(dir.c_str(), 0770);
        if (access(dir.c_str(), W_OK) == 0)
            return dir;
    }
    return "/tmp";
}

std::string readFile(const std::string &path)
{
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return in ? s.str() : "(cannot read)\n";
}

const char *kindName(Kind k)
{
    switch (k) {
    case Kind::NoteOn: return "note_on";
    case Kind::NoteOff: return "note_off";
    case Kind::PolyPressure: return "poly_pressure";
    case Kind::Bend: return "bend";
    case Kind::Mod: return "mod";
    case Kind::ChannelPressure: return "channel_pressure";
    case Kind::Cc: return "cc_knob";
    case Kind::Other: return "other_event";
    case Kind::Transport: return "transport";
    case Kind::Cycle: return "cycle";
    case Kind::NoTransport: return "no_transport";
    case Kind::Condition: return "condition";
    case Kind::BackOn: return "back_on";
    case Kind::BackOff: return "back_off";
    case Kind::BackFailed: return "back_failed";
    case Kind::CameBack: return "came_back";
    }
    return "?";
}

} // namespace

int64_t nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void Worker::note(const std::string &line)
{
    const std::lock_guard lock(logMutex_);
    if (logBuffer_.size() < 4u * 1024 * 1024)
        logBuffer_ += line + "\n";
}

void Worker::start(const std::string &header)
{
    if (running())
        return;
    header_ = header;
    startNs_ = nowNs();
    heldChannel_.fill(-1);
    pendingPressure_.fill(-1);
    sentPressure_.fill(-1);
    backHeld_.fill(false);
    Record stale;
    while (ring_.pop(stale)) {}
    logRunning_ = true;
    logThread_ = std::thread([this] { logMain(); });
    running_.store(true, std::memory_order_release);
    midiThread_ = std::thread([this] { midiMain(); });
}

void Worker::stop()
{
    if (!running_.exchange(false))
        return;
    midiThread_.join();
    logRunning_ = false;
    logThread_.join();
}

// ---------------------------------------------------------------------------------- log thread

void Worker::logMain()
{
    char name[96];
    static std::atomic<int> instance{0};
    const time_t t = time(nullptr);
    tm local{};
    localtime_r(&t, &local);
    char stamp[32];
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
    snprintf(name, sizeof(name), "/probe-%s-%d-%d.csv", stamp, static_cast<int>(getpid()), instance++);
    FILE *file = fopen((logDirectory() + name).c_str(), "w");
    size_t written = 0;
    for (bool last = false; !last;) {
        last = !logRunning_;
        std::string chunk;
        {
            const std::lock_guard lock(logMutex_);
            chunk.swap(logBuffer_);
        }
        if (file && !chunk.empty() && written < kMaxLogBytes) {
            written += fwrite(chunk.data(), 1, chunk.size(), file);
            fflush(file);
        }
        for (int i = 0; i < 10 && logRunning_; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (file)
        fclose(file);
}

void Worker::logSystem()
{
    note("# PadProbe 0.2.1 " + header_);
    note("# uid=" + std::to_string(getuid()) + " pid=" + std::to_string(getpid()));
    note("# /proc/asound/cards\n" + readFile("/proc/asound/cards"));
    note("# /proc/asound/seq/clients (who uses the sequencer)\n" + readFile("/proc/asound/seq/clients"));
    // Raw MIDI ports show the process that holds them: the answer to "is the DIN port free?"
    if (DIR *dir = opendir("/proc/asound")) {
        while (const dirent *card = readdir(dir)) {
            if (strncmp(card->d_name, "card", 4) != 0 || !isdigit(card->d_name[4]))
                continue;
            const std::string base = std::string("/proc/asound/") + card->d_name;
            if (DIR *sub = opendir(base.c_str())) {
                while (const dirent *entry = readdir(sub))
                    if (strncmp(entry->d_name, "midi", 4) == 0)
                        note("# " + base + "/" + entry->d_name + "\n" + readFile(base + "/" + entry->d_name));
                closedir(sub);
            }
        }
        closedir(dir);
    }
    note("ms,kind,host_channel,pitch,note_id,sample_offset,value,cc,ppq,bar,condition,flags");
}

// --------------------------------------------------------------------------------- MIDI thread

void Worker::openSeq()
{
    snd_seq_t *seq = nullptr;
    const int error = snd_seq_open(&seq, "default", SND_SEQ_OPEN_OUTPUT, SND_SEQ_NONBLOCK);
    if (error < 0) {
        note(std::string("# ALSA sequencer: cannot open: ") + snd_strerror(error));
        return;
    }
    snd_seq_set_client_name(seq, "PadProbe");
    ownPort_ = snd_seq_create_simple_port(seq, "out", SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_NO_EXPORT,
                                          SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    // Only this port can be subscribed to by others. "out" is private: if Maschine listened to it,
    // everything we send to a synth would come back in.
    backPort_ = snd_seq_create_simple_port(seq, "notes back", SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ,
                                           SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    seq_ = seq;
    note("# ALSA sequencer: open, client " + std::to_string(snd_seq_client_id(seq)) + " port "
         + std::to_string(ownPort_) + ", port for notes back " + std::to_string(backPort_));
}

void Worker::listPorts()
{
    auto *seq = static_cast<snd_seq_t *>(seq_);
    if (!seq)
        return;
    std::vector<Port> found;
    snd_seq_client_info_t *client;
    snd_seq_port_info_t *port;
    snd_seq_client_info_alloca(&client);
    snd_seq_port_info_alloca(&port);
    snd_seq_client_info_set_client(client, -1);
    while (snd_seq_query_next_client(seq, client) >= 0) {
        const int id = snd_seq_client_info_get_client(client);
        const bool hardware = snd_seq_client_info_get_type(client) == SND_SEQ_KERNEL_CLIENT;
        snd_seq_port_info_set_client(port, id);
        snd_seq_port_info_set_port(port, -1);
        while (snd_seq_query_next_port(seq, port) >= 0) {
            const unsigned caps = snd_seq_port_info_get_capability(port);
            const bool writable = (caps & SND_SEQ_PORT_CAP_WRITE) && (caps & SND_SEQ_PORT_CAP_SUBS_WRITE);
            const std::string name = std::string(snd_seq_client_info_get_name(client)) + ":"
                                     + snd_seq_port_info_get_name(port);
            // Offer hardware ports only. Sending into Maschine's own input, or into "Midi Through"
            // that Maschine may listen to, would feed our notes back to us in a loop.
            const bool offer = hardware && writable && id != 0 && name.find("Through") == std::string::npos;
            note("# port " + std::to_string(id) + ":" + std::to_string(snd_seq_port_info_get_port(port)) + " '" + name
                 + "' " + (hardware ? "kernel" : "user") + (writable ? " writable" : "")
                 + (offer ? " -> offered as " + std::to_string(found.size() + 1) : ""));
            if (offer)
                found.push_back({id, snd_seq_port_info_get_port(port), name});
        }
    }
    const std::lock_guard lock(portMutex_);
    ports_ = std::move(found);
}

std::string Worker::portName(int index)
{
    if (index == 0)
        return "Off";
    const std::lock_guard lock(portMutex_);
    if (index > static_cast<int>(ports_.size()))
        return std::to_string(index) + ": -";
    return std::to_string(index) + ": " + ports_[index - 1].name;
}

void Worker::disconnect()
{
    if (!connected_)
        return;
    releaseHeld();
    snd_seq_disconnect_to(static_cast<snd_seq_t *>(seq_), ownPort_, target_.client, target_.port);
    note("# disconnected from " + target_.name);
    connected_ = 0;
}

void Worker::connect(int index)
{
    disconnect();
    if (!seq_ || index == 0)
        return;
    listPorts();  // a USB device may have come or gone
    {
        const std::lock_guard lock(portMutex_);
        if (index > static_cast<int>(ports_.size()))
            return;
        target_ = ports_[index - 1];
    }
    const int error = snd_seq_connect_to(static_cast<snd_seq_t *>(seq_), ownPort_, target_.client, target_.port);
    note("# connect to '" + target_.name + "': " + (error < 0 ? snd_strerror(error) : "OK"));
    if (error >= 0)
        connected_ = index;
}

void Worker::send(int type, int a, int b, int channel, bool back)
{
    if (!seq_ || (back ? backPort_ < 0 : !connected_))
        return;
    snd_seq_event_t ev;
    snd_seq_ev_clear(&ev);
    snd_seq_ev_set_source(&ev, back ? backPort_ : ownPort_);
    snd_seq_ev_set_subs(&ev);
    snd_seq_ev_set_direct(&ev);
    switch (type) {
    case SND_SEQ_EVENT_NOTEON: snd_seq_ev_set_noteon(&ev, channel, a, b); break;
    case SND_SEQ_EVENT_NOTEOFF: snd_seq_ev_set_noteoff(&ev, channel, a, b); break;
    case SND_SEQ_EVENT_KEYPRESS: snd_seq_ev_set_keypress(&ev, channel, a, b); break;
    case SND_SEQ_EVENT_CHANPRESS: snd_seq_ev_set_chanpress(&ev, channel, b); break;
    case SND_SEQ_EVENT_PITCHBEND: snd_seq_ev_set_pitchbend(&ev, channel, b); break;
    default: snd_seq_ev_set_controller(&ev, channel, a, b); break;
    }
    const int error = snd_seq_event_output_direct(static_cast<snd_seq_t *>(seq_), &ev);
    if (error < 0 && sendErrors_++ < 20)
        note(std::string("# send failed: ") + snd_strerror(error));
}

void Worker::releaseHeld()
{
    for (int pitch = 0; pitch < 128; ++pitch) {
        if (heldChannel_[pitch] >= 0)
            send(SND_SEQ_EVENT_NOTEOFF, pitch, 0, heldChannel_[pitch]);
        heldChannel_[pitch] = -1;
        pendingPressure_[pitch] = -1;
    }
}

void Worker::handle(const Record &r)
{
    char line[240];
    snprintf(line, sizeof(line), "%.3f,%s,%d,%d,%d,%d,%.5f,%d,%.5f,%.5f,%d,%d", static_cast<double>(r.ns - startNs_) / 1e6,
             kindName(r.kind), r.channel, r.pitch, r.noteId, r.offset, static_cast<double>(r.value), r.cc,
             r.ppq, r.bar, r.condition, r.flags);
    note(line);

    const int channel = channel_.load(std::memory_order_relaxed);
    const bool pitched = r.pitch >= 0 && r.pitch < 128;
    switch (r.kind) {
    case Kind::NoteOn:
        if (!pitched)
            break;
        heldChannel_[r.pitch] = channel;  // the note-off must go to this channel, whatever the knob says then
        pendingPressure_[r.pitch] = sentPressure_[r.pitch] = -1;
        send(SND_SEQ_EVENT_NOTEON, r.pitch, std::max(1, to7bit(r.value)), channel);
        break;
    case Kind::NoteOff:
        if (!pitched)
            break;
        send(SND_SEQ_EVENT_NOTEOFF, r.pitch, to7bit(r.value), heldChannel_[r.pitch] >= 0 ? heldChannel_[r.pitch] : channel);
        heldChannel_[r.pitch] = -1;
        pendingPressure_[r.pitch] = -1;
        break;
    case Kind::PolyPressure:
        if (pitched && heldChannel_[r.pitch] >= 0)
            pendingPressure_[r.pitch] = to7bit(r.value);  // only the newest value is worth sending
        break;
    case Kind::Bend:
        send(SND_SEQ_EVENT_PITCHBEND, 0,
             std::clamp(static_cast<int>(std::lround(r.value * 16384.f)) - 8192, -8192, 8191), channel);
        break;
    case Kind::Mod: send(SND_SEQ_EVENT_CONTROLLER, 1, to7bit(r.value), channel); break;
    case Kind::ChannelPressure: send(SND_SEQ_EVENT_CHANPRESS, 0, to7bit(r.value), channel); break;
    case Kind::Cc: send(SND_SEQ_EVENT_CONTROLLER, r.cc, to7bit(r.value), channel); break;
    case Kind::BackOn:
    case Kind::BackOff:
        if (!pitched || r.cc != 2)
            break;
        backHeld_[r.pitch] = r.kind == Kind::BackOn;
        send(r.kind == Kind::BackOn ? SND_SEQ_EVENT_NOTEON : SND_SEQ_EVENT_NOTEOFF, r.pitch,
             std::max(1, to7bit(r.value)), 0, true);
        break;
    default: break;  // log only
    }
}

void Worker::flushPressure()
{
    for (int pitch = 0; pitch < 128; ++pitch) {
        if (pendingPressure_[pitch] < 0)
            continue;
        if (pendingPressure_[pitch] != sentPressure_[pitch])
            send(SND_SEQ_EVENT_KEYPRESS, pitch, pendingPressure_[pitch], heldChannel_[pitch]);
        sentPressure_[pitch] = pendingPressure_[pitch];
        pendingPressure_[pitch] = -1;
    }
}

void Worker::midiMain()
{
    logSystem();
    // Modest real-time priority, far below audio. Failing is fine: the log says which one we got.
    sched_param param{};
    param.sched_priority = 5;
    const int rt = pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);
    note(std::string("# MIDI thread real-time priority: ") + (rt == 0 ? "granted" : strerror(rt)));
    openSeq();
    listPorts();

    int lastWanted = 0;
    int64_t wantedSince = nowNs(), lastFlush = 0;
    uint32_t lastDropped = 0;
    while (running()) {
        Record r;
        while (ring_.pop(r))  // notes first ...
            handle(r);
        const int64_t now = nowNs();
        if (now - lastFlush >= kPressureIntervalNs) {  // ... pressure after them, thinned out
            flushPressure();
            lastFlush = now;
        }
        const int wanted = wantedPort_.load(std::memory_order_relaxed);
        if (wanted != lastWanted) {
            lastWanted = wanted;
            wantedSince = now;
        } else if (wanted != connected_ && wantedSince && now - wantedSince > kPortSettleNs) {
            connect(wanted);
            wantedSince = 0;  // one attempt per turn of the knob
        }
        const uint32_t dropped = dropped_.load(std::memory_order_relaxed);
        if (dropped != lastDropped)
            note("# ring full, records dropped so far: " + std::to_string(dropped));
        lastDropped = dropped;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // What arrived just before the stop still belongs in the log, and its note-offs on the wire.
    Record rest;
    while (ring_.pop(rest))
        handle(rest);
    for (int pitch = 0; pitch < 128; ++pitch)
        if (backHeld_[pitch])
            send(SND_SEQ_EVENT_NOTEOFF, pitch, 0, 0, true);
    disconnect();
    if (seq_)
        snd_seq_close(static_cast<snd_seq_t *>(seq_));
    seq_ = nullptr;
    note("# stopped");
}

} // namespace probe
