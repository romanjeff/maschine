// config.json: the hand-written JSON reader (ruling 25) and what bridged makes of each device entry.
#include "daemon/Config.h"
#include "tests/Check.h"
#include "tests/ShmTest.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace bridge;

namespace {

struct Lines {
    std::vector<std::string> lines;
    Report sink() { return [this](const std::string& s) { lines.push_back(s); }; }
    int containing(const std::string& a, const std::string& b = "") const {
        int n = 0;
        for (const auto& l : lines)
            if (l.find(a) != std::string::npos && (b.empty() || l.find(b) != std::string::npos)) ++n;
        return n;
    }
    void print(const char* test) const {
        for (const auto& l : lines) printf("%s: log: %s\n", test, l.c_str());
    }
};

const char* kGood = R"({ "devices": [
  { "match": "Syntakt", "enabled": true, "mode": "overbridge", "profile": "low",
    "sources": ["Main", "Track 1", "Track 2"], "name": "Syntakt" },
  { "match": "ABC123", "enabled": false, "mode": "class-compliant", "profile": "safe", "sources": [] }
] }
)";

} // namespace

// Every key of the brief's example comes through, defaults fill what is left out.
static void parsesTheBriefsExample() {
    Lines log;
    const Config c = parseConfig(kGood, log.sink());
    log.print("parsesTheBriefsExample");
    CHECK(log.lines.empty());
    CHECK(c.devices.size() == 2);
    if (c.devices.size() != 2) return;
    const DeviceConfig& a = c.devices[0];
    CHECK(a.match == "Syntakt" && a.enabled && a.mode == "overbridge" && a.profile == Profile::Low);
    CHECK((a.sources == std::vector<std::string>{"Main", "Track 1", "Track 2"}));
    CHECK(a.name == "Syntakt" && a.error.empty() && a.line == 2);
    const DeviceConfig& b = c.devices[1];
    CHECK(b.match == "ABC123" && !b.enabled && b.mode == "class-compliant" && b.profile == Profile::Safe);
    CHECK(b.sources.empty() && b.name.empty() && b.line == 4);

    Lines log2;
    const Config d = parseConfig(R"({"devices":[{"match":"X","enabled":true,"mode":"sim"}]})", log2.sink());
    CHECK(d.devices.size() == 1 && d.devices[0].profile == Profile::Low && d.devices[0].error.empty());
    CHECK(log2.lines.empty());
}

// Review Focus 5: one bad device entry is disabled with ONE log line naming its line number and the key; the other
// devices run.
static void configErrorDisablesOnlyThatDevice() {
    const char* text = R"({ "devices": [
  { "match": "Syntakt", "enabled": true, "mode": "overbridge" },
  { "match": "Digitone",
    "enabled": true,
    "profile": "fast",
    "mode": "overbridge",
    "name": 42 },
  { "match": "Heat", "enabled": true, "mode": "overbridge", "sources": ["Main", 7] },
  { "match": "Rytm", "enabled": true, "mode": "overbridge", "name": "0123456789012345678901234567890123456789012345678" },
  { "match": "Takt", "enabled": "yes", "mode": "overbridge" },
  { "enabled": true, "mode": "overbridge" },
  { "match": "Box", "enabled": true, "mode": "usb-magic" },
  { "match": "Last", "enabled": true, "mode": "class-compliant" }
] }
)";
    Lines log;
    const Config c = parseConfig(text, log.sink());
    log.print("configErrorDisablesOnlyThatDevice");
    CHECK(c.devices.size() == 8);
    if (c.devices.size() != 8) return;
    // Good ones run.
    CHECK(c.devices[0].enabled && c.devices[0].error.empty());
    CHECK(c.devices[7].enabled && c.devices[7].error.empty());
    // Each bad one is disabled, with one line naming the line of the bad value and the key.
    for (int i = 1; i <= 6; ++i) CHECK(!c.devices[size_t(i)].enabled && !c.devices[size_t(i)].error.empty());
    CHECK(log.lines.size() == 6);
    CHECK(log.containing("line 5:", "\"profile\"") == 1);   // the first error of the entry only (not "name")
    CHECK(log.containing("\"name\"") == 1);                 // only the Rytm one
    CHECK(log.containing("line 8:", "\"sources\"") == 1);
    CHECK(log.containing("line 9:", "\"name\"") == 1);
    CHECK(log.containing("line 10:", "\"enabled\"") == 1);
    CHECK(log.containing("line 11:", "\"match\"") == 1);
    CHECK(log.containing("line 12:", "\"mode\"") == 1);
    CHECK(log.containing("disabled") == 6);
    // A device whose entry is bad is found, disabled, rather than falling through to another entry.
    const DeviceConfig* d = c.find("SER1", "Elektron Digitone");
    CHECK(d == &c.devices[1] && !d->enabled);
}

// Unknown keys: one warning line each, never fatal.
static void unknownKeysAreReportedNotFatal() {
    const char* text = R"({ "version": 2,
  "devices": [
    { "match": "Syntakt", "enabled": true, "mode": "overbridge", "colour": "red",
      "extra": { "nested": [1, 2, {"x": null}] } }
  ]
}
)";
    Lines log;
    const Config c = parseConfig(text, log.sink());
    log.print("unknownKeysAreReportedNotFatal");
    CHECK(c.devices.size() == 1 && c.devices[0].enabled && c.devices[0].error.empty());
    CHECK(log.lines.size() == 3);
    CHECK(log.containing("line 1:", "\"version\"") == 1);
    CHECK(log.containing("line 3:", "\"colour\"") == 1);
    CHECK(log.containing("line 4:", "\"extra\"") == 1);
    CHECK(log.containing("unknown") == 3);
}

// A file that is not valid JSON: no devices, one line with the line number. A missing file: no devices, one line.
static void syntaxErrorsAndMissingFile() {
    struct Case { const char* text; int line; } cases[] = {
        {"{ \"devices\": [\n  { \"match\": \"A\", }\n] }", 2},              // trailing comma
        {"{ \"devices\": [\n\n  { \"match\": \"A\" \n] }", 4},               // missing }
        {"{ \"devices\": [] } x", 1},                                       // trailing garbage
        {"{ \"devices\": [ { \"match\": \"A\nB\" } ] }", 1},                 // control character in a string
        {"{ \"devices\": 01 }", 1},                                          // leading zero
        {"", 1},
        {"[1, 2]", 1},                                                       // not an object
        {"{ \"devices\": {} }", 1},                                          // devices not an array
        {"{ \"devices\": [ \"Syntakt\" ] }", 1},                             // entry not an object
    };
    for (const Case& k : cases) {
        Lines log;
        const Config c = parseConfig(k.text, log.sink());
        const bool ok = log.lines.size() == 1 && log.containing("line " + std::to_string(k.line) + ":") == 1;
        if (!ok) { printf("syntaxErrorsAndMissingFile: case %s\n", k.text); log.print("syntaxErrorsAndMissingFile"); }
        CHECK(ok);
        // Entries that are not objects are dropped with the one line; nothing else runs from a broken file.
        CHECK(c.devices.empty());
    }
    // Nesting too deep is an error, not a stack overflow.
    std::string deep = "{\"devices\":[],\"x\":" + std::string(10000, '[') + std::string(10000, ']') + "}";
    Lines log;
    CHECK(parseConfig(deep, log.sink()).devices.empty() && log.lines.size() == 1);

    TempDir dir;
    Lines missing;
    const Config c = loadConfig(dir.file("config.json"), missing.sink());
    CHECK(c.devices.empty() && missing.lines.size() == 1 && missing.containing("config.json") == 1);
}

// Strings: escapes, \u (with surrogate pairs) to UTF-8, a BOM is skipped; numbers in JSON's grammar.
static void stringsAndNumbers() {
    Lines log;
    const Config c = parseConfig("\xEF\xBB\xBF{\"devices\":[{\"match\":\"A\\\"\\\\\\/\\n\\u00e9\\ud83c\\udfb9\","
                                 "\"enabled\":true,\"mode\":\"sim\",\"sim_abort_after_ms\":2.5e2}]}",
                                 log.sink());
    log.print("stringsAndNumbers");
    CHECK(c.devices.size() == 1 && log.lines.empty());
    if (c.devices.size() == 1) {
        CHECK(c.devices[0].match == "A\"\\/\n\xC3\xA9\xF0\x9F\x8E\xB9");
        CHECK(c.devices[0].sim_abort_after_ms == 250);
    }
    Lines bad;
    const Config d = parseConfig("{\"devices\":[{\"match\":\"\\ud83c\",\"enabled\":true,\"mode\":\"sim\"}]}", bad.sink());
    CHECK(d.devices.empty() && bad.lines.size() == 1);   // a lone surrogate is a syntax error
    Lines frac;
    const Config e = parseConfig("{\"devices\":[{\"match\":\"A\",\"enabled\":true,\"mode\":\"sim\","
                                 "\"sim_abort_after_ms\":1.5}]}", frac.sink());
    CHECK(e.devices.size() == 1 && !e.devices[0].enabled && frac.containing("\"sim_abort_after_ms\"") == 1);
    // sim keys outside mode sim are errors: they would mean nothing there.
    Lines simOnly;
    const Config f = parseConfig("{\"devices\":[{\"match\":\"A\",\"enabled\":true,\"mode\":\"overbridge\","
                                 "\"sim_abort_after_ms\":100}]}", simOnly.sink());
    CHECK(f.devices.size() == 1 && !f.devices[0].enabled && simOnly.lines.size() == 1);
}

// match: an exact serial wins over a substring of the product name; otherwise the first entry whose match is part of
// the product name.
static void matchingBySerialOrProduct() {
    Lines log;
    const Config c = parseConfig(R"({"devices":[
        {"match":"Syntakt","enabled":true,"mode":"overbridge"},
        {"match":"Elektron","enabled":true,"mode":"overbridge"},
        {"match":"S0042","enabled":false,"mode":"overbridge"}]})", log.sink());
    CHECK(c.devices.size() == 3 && log.lines.empty());
    if (c.devices.size() != 3) return;
    CHECK(c.find("S0001", "Elektron Syntakt") == &c.devices[0]);
    CHECK(c.find("S0042", "Elektron Syntakt") == &c.devices[2]);
    CHECK(c.find("S0001", "Elektron Digitakt") == &c.devices[1]);
    CHECK(c.find("S0001", "Behringer UMC") == nullptr);
    CHECK(c.find("S0001", "syntakt") == nullptr);   // case matters: names are as the device reports them
}

// Task 11 bug 1: Elektron boxes in Overbridge mode all report serial 000000000001. A serial picks an entry only while
// no other plugged device has it (the supervisor says so: serial_shared); then the product name does. An entry with
// "port" (the sysfs port path, "1-1.4") is only for the device on that port, and goes first: two boxes of one model
// can be told apart.
static void sharedSerialFallsBackToProductAndPort() {
    Lines log;
    const Config c = parseConfig(R"({"devices":[
        {"match":"000000000001","enabled":true,"mode":"overbridge","name":"by serial"},
        {"match":"Syntakt","enabled":true,"mode":"overbridge","name":"Syntakt"},
        {"match":"Analog Four","enabled":true,"mode":"overbridge","name":"A4"},
        {"match":"Analog Four","port":"1-1.3","enabled":true,"mode":"overbridge","name":"A4 left"},
        {"match":"000000000001","port":"1-1.5","enabled":true,"mode":"overbridge","name":"serial at 1-1.5"}]})",
                                 log.sink());
    log.print("sharedSerialFallsBackToProductAndPort");
    CHECK(c.devices.size() == 5 && log.lines.empty());
    if (c.devices.size() != 5) return;
    CHECK(c.devices[3].port == "1-1.3" && c.devices[0].port.empty());
    const std::string ser = "000000000001";
    CHECK(c.find(ser, "Elektron Syntakt", "1-1.4", false) == &c.devices[0]);   // alone: the serial is the device's
    CHECK(c.find(ser, "Elektron Syntakt", "1-1.4", true) == &c.devices[1]);    // shared: by product
    CHECK(c.find(ser, "Analog Four MKII", "1-1.2", true) == &c.devices[2]);
    CHECK(c.find(ser, "Analog Four MKII", "1-1.3", true) == &c.devices[3]);    // its port's entry first
    CHECK(c.find(ser, "Analog Four MKII", "1-1.3", false) == &c.devices[3]);
    CHECK(c.find(ser, "Elektron Digitone", "1-1.5", true) == &c.devices[4]);   // serial + port: unambiguous
    CHECK(c.find(ser, "Elektron Digitone", "1-1.6", true) == nullptr);
    CHECK(c.find("S7", "Analog Four MKII", "", false) == &c.devices[2]);       // port unknown: no port entry
    CHECK(c.find(ser, "Elektron Syntakt") == &c.devices[0]);                   // the old two-argument form

    Lines bad;
    const Config b = parseConfig(R"({"devices":[
        {"match":"A","enabled":true,"mode":"overbridge","port":5},
        {"match":"B","enabled":true,"mode":"overbridge","port":"1-1/../x"},
        {"match":"C","enabled":true,"mode":"overbridge","port":""}]})", bad.sink());
    bad.print("sharedSerialFallsBackToProductAndPort");
    CHECK(b.devices.size() == 3 && bad.lines.size() == 3 && bad.containing("\"port\"") == 3);
    for (const DeviceConfig& d : b.devices) CHECK(!d.enabled && !d.error.empty());
}

// Fix round 1: an error key before "match" still leaves the entry findable, so its device is disabled rather than
// served by a broader entry further down.
static void errorBeforeMatchStillDisablesItsDevice() {
    Lines log;
    const Config c = parseConfig(R"({"devices":[
        {"profile":"fast","match":"Syntakt","enabled":true,"mode":"overbridge"},
        {"match":"Elektron","enabled":true,"mode":"overbridge","sources":["Main"]}]})", log.sink());
    log.print("errorBeforeMatchStillDisablesItsDevice");
    CHECK(c.devices.size() == 2);
    if (c.devices.size() != 2) return;
    const DeviceConfig* d = c.find("S0001", "Elektron Syntakt");
    CHECK(d == &c.devices[0]);
    CHECK(d && !d->enabled && !d->error.empty());
    CHECK(log.lines.size() == 1 && log.containing("line 2:", "\"profile\"") == 1);
    CHECK(c.find("S0002", "Elektron Digitakt") == &c.devices[1]);
}

// Ruling 60: the experimental in-flight knobs. Valid values come through; a bad one is a warning naming its line and
// the default is used (the device stays enabled); not set = 0 (the back end's default, 1 and 1); other modes: ignored.
static void usbFlightKnobsAreAWarningNotAnError() {
    Lines log;
    const Config c = parseConfig(R"({"devices":[
        {"match":"Syntakt","enabled":true,"mode":"overbridge","usb_in_flight":3,"usb_out_flight":2},
        {"match":"Analog Four","enabled":true,"mode":"overbridge","usb_in_flight":7,
         "usb_out_flight":"2"},
        {"match":"Digitone","enabled":true,"mode":"overbridge","usb_in_flight":1.5},
        {"match":"Heat","enabled":true,"mode":"overbridge"},
        {"match":"bento","enabled":true,"mode":"class-compliant","usb_in_flight":2}]})", log.sink());
    log.print("usbFlightKnobsAreAWarningNotAnError");
    CHECK(c.devices.size() == 5);
    if (c.devices.size() != 5) return;
    const DeviceConfig &st = c.devices[0], &a4 = c.devices[1], &dn = c.devices[2], &heat = c.devices[3],
                       &bento = c.devices[4];
    CHECK(st.usb_in_flight == 3 && st.usb_out_flight == 2 && st.enabled && st.error.empty());
    CHECK(a4.usb_in_flight == 0 && a4.usb_out_flight == 0 && a4.enabled && a4.error.empty());
    CHECK(dn.usb_in_flight == 0 && dn.enabled && dn.error.empty());
    CHECK(heat.usb_in_flight == 0 && heat.usb_out_flight == 0);
    CHECK(bento.usb_in_flight == 0 && bento.enabled && bento.error.empty());
    CHECK(log.lines.size() == 4);
    CHECK(log.containing("line 3:", "\"usb_in_flight\" must be a whole number from 1 to 4, not 7; the default (1) is used") == 1);
    CHECK(log.containing("line 4:", "\"usb_out_flight\" must be a whole number from 1 to 4, not \"2\"") == 1);
    CHECK(log.containing("line 5:", "not 1.5") == 1);
    CHECK(log.containing("line 7:", "for mode \"overbridge\" only") == 1);
    CHECK(log.containing("disabled") == 0);
}

int main() {
    usbFlightKnobsAreAWarningNotAnError();
    errorBeforeMatchStillDisablesItsDevice();
    parsesTheBriefsExample();
    configErrorDisablesOnlyThatDevice();
    unknownKeysAreReportedNotFatal();
    syntaxErrorsAndMissingFile();
    stringsAndNumbers();
    matchingBySerialOrProduct();
    sharedSerialFallsBackToProductAndPort();
    printf("config_test: %d failed\n", checkFailures);
    return checkExit();
}
