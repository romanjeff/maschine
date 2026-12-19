// See Config.h. The JSON reader is RFC 8259's grammar, nothing more: no comments, no trailing commas.
#include "daemon/Config.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <utility>

namespace bridge {

namespace {

struct Value {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    int line = 0;                 // where the value starts
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Value> items;     // Array
    struct Member;
    std::vector<Member> members;  // Object, in file order
};

struct Value::Member {
    std::string key;
    int line;                     // of the key
    Value value;
};

constexpr int kMaxDepth = 64;     // deeper nesting is an error, never a deep recursion
constexpr size_t kMaxName = 47;   // SourceInfo/SegmentHeader names are char[48]

class Reader {
public:
    explicit Reader(const std::string& text) : s_(text) {}

    bool parse(Value& out, std::string& err, int& errLine) {
        if (s_.compare(0, 3, "\xEF\xBB\xBF") == 0) i_ = 3;   // a UTF-8 byte order mark, as some editors write
        ws();
        bool ok = value(out, 0);
        if (ok) {
            ws();
            if (i_ != s_.size()) ok = fail("unexpected " + here() + " after the end of the document");
        }
        if (!ok) { err = err_; errLine = errLine_; }
        return ok;
    }

private:
    bool fail(const std::string& m) {
        if (err_.empty()) { err_ = m; errLine_ = line_; }
        return false;
    }
    std::string here() const {
        if (i_ >= s_.size()) return "end of file";
        const unsigned char c = static_cast<unsigned char>(s_[i_]);
        if (c < 0x20 || c >= 0x7f) { char b[16]; snprintf(b, sizeof b, "byte 0x%02x", c); return b; }
        return std::string("'") + char(c) + "'";
    }
    void ws() {
        for (; i_ < s_.size(); ++i_) {
            const char c = s_[i_];
            if (c == '\n') ++line_;
            else if (c != ' ' && c != '\t' && c != '\r') break;
        }
    }
    bool eat(char c) {
        if (i_ < s_.size() && s_[i_] == c) { ++i_; return true; }
        return false;
    }

    bool value(Value& v, int depth) {
        if (depth > kMaxDepth) return fail("nesting deeper than " + std::to_string(kMaxDepth));
        v.line = line_;
        if (i_ >= s_.size()) return fail("unexpected end of file");
        const char c = s_[i_];
        if (c == '{') return object(v, depth);
        if (c == '[') return array(v, depth);
        if (c == '"') { v.type = Value::String; return string(v.str); }
        if (c == '-' || (c >= '0' && c <= '9')) { v.type = Value::Number; return number(v.num); }
        if (literal("true")) { v.type = Value::Bool; v.b = true; return true; }
        if (literal("false")) { v.type = Value::Bool; v.b = false; return true; }
        if (literal("null")) { v.type = Value::Null; return true; }
        return fail("expected a value, found " + here());
    }

    bool literal(const char* word) {
        const size_t n = strlen(word);
        if (s_.compare(i_, n, word) != 0) return false;
        i_ += n;
        return true;
    }

    bool object(Value& v, int depth) {
        v.type = Value::Object;
        ++i_;   // '{'
        ws();
        if (eat('}')) return true;
        for (;;) {
            ws();
            if (i_ >= s_.size() || s_[i_] != '"') return fail("expected a key in quotes, found " + here());
            Value::Member m;
            m.line = line_;
            if (!string(m.key)) return false;
            ws();
            if (!eat(':')) return fail("expected ':' after \"" + m.key + "\", found " + here());
            ws();
            if (!value(m.value, depth + 1)) return false;
            v.members.push_back(std::move(m));
            ws();
            if (eat('}')) return true;
            if (!eat(',')) return fail("expected ',' or '}', found " + here());
        }
    }

    bool array(Value& v, int depth) {
        v.type = Value::Array;
        ++i_;   // '['
        ws();
        if (eat(']')) return true;
        for (;;) {
            ws();
            Value item;
            if (!value(item, depth + 1)) return false;
            v.items.push_back(std::move(item));
            ws();
            if (eat(']')) return true;
            if (!eat(',')) return fail("expected ',' or ']', found " + here());
        }
    }

    bool hex4(uint32_t& out) {
        out = 0;
        for (int k = 0; k < 4; ++k, ++i_) {
            if (i_ >= s_.size()) return fail("unexpected end of file in \\u");
            const char c = s_[i_];
            int d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return fail("expected a hex digit in \\u, found " + here());
            out = out * 16 + uint32_t(d);
        }
        return true;
    }

    static void utf8(uint32_t cp, std::string& out) {
        if (cp < 0x80) out += char(cp);
        else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
            out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F));
        } else {
            out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 0x3F));
            out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F));
        }
    }

    bool string(std::string& out) {
        ++i_;   // '"'
        for (;;) {
            if (i_ >= s_.size()) return fail("unexpected end of file in a string");
            const unsigned char c = static_cast<unsigned char>(s_[i_]);
            if (c == '"') { ++i_; return true; }
            if (c < 0x20) return fail("control character (" + here() + ") in a string");
            if (c != '\\') { out += char(c); ++i_; continue; }
            ++i_;
            if (i_ >= s_.size()) return fail("unexpected end of file in a string");
            const char e = s_[i_++];
            switch (e) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                uint32_t cp;
                if (!hex4(cp)) return false;
                if (cp >= 0xDC00 && cp <= 0xDFFF) return fail("\\u: a low surrogate without a high one");
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    uint32_t lo;
                    if (!(eat('\\') && eat('u'))) return fail("\\u: a high surrogate without a low one");
                    if (!hex4(lo)) return false;
                    if (lo < 0xDC00 || lo > 0xDFFF) return fail("\\u: a high surrogate without a low one");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                if (cp == 0) return fail("\\u0000 is not allowed");
                utf8(cp, out);
                break;
            }
            default:
                --i_;
                return fail("unknown escape \\" + here());
            }
        }
    }

    bool number(double& out) {
        const size_t start = i_;
        auto digits = [&] {
            const size_t from = i_;
            while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
            return i_ > from;
        };
        eat('-');
        if (eat('0')) {
            if (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') return fail("a number may not start with 0");
        } else if (!digits()) {
            return fail("expected a digit, found " + here());
        }
        if (eat('.') && !digits()) return fail("expected a digit after '.', found " + here());
        if (i_ < s_.size() && (s_[i_] == 'e' || s_[i_] == 'E')) {
            ++i_;
            if (!eat('+')) eat('-');
            if (!digits()) return fail("expected a digit in the exponent, found " + here());
        }
        const std::string text = s_.substr(start, i_ - start);
        errno = 0;
        out = strtod(text.c_str(), nullptr);   // bridged never changes the "C" locale
        if (errno == ERANGE || !std::isfinite(out)) return fail("number out of range: " + text);
        return true;
    }

    const std::string& s_;
    size_t i_ = 0;
    int line_ = 1;
    std::string err_;
    int errLine_ = 0;
};

const char* typeName(Value::Type t) {
    switch (t) {
    case Value::Null: return "null";
    case Value::Bool: return "true or false";
    case Value::Number: return "a number";
    case Value::String: return "a string";
    case Value::Array: return "an array";
    case Value::Object: return "an object";
    }
    return "?";
}

std::string quoted(const std::string& s) { return "\"" + s + "\""; }

// Checks one device entry; the first problem only.
class EntryReader {
public:
    EntryReader(const Value& v, int index, const std::string& origin, const Report& report)
        : v_(v), index_(index), origin_(origin), report_(report) {}

    DeviceConfig read() {
        DeviceConfig d;
        d.line = v_.line;
        bool hasMatch = false, hasEnabled = false, hasMode = false;
        int simLine = 0, flightLine = 0;
        std::string simKey;
        std::set<std::string> seen;
        // "match" first, wherever it stands: an entry disabled by an error before it must still be found by
        // Config::find (and so disable its device), never let a broader entry serve the device instead.
        // The same for "port": an entry for one socket only, disabled by an error, must not disable the others.
        for (const Value::Member& m : v_.members)
            if (m.key == "match" && m.value.type == Value::String && !m.value.str.empty()) {
                d.match = m.value.str;
                break;
            }
        for (const Value::Member& m : v_.members)
            if (m.key == "port" && m.value.type == Value::String && !m.value.str.empty()) {
                d.port = m.value.str;
                break;
            }
        for (const Value::Member& m : v_.members) {
            const Value& x = m.value;
            if (!seen.insert(m.key).second) { error(m.line, quoted(m.key) + " is given twice", d); break; }
            if (m.key == "match") {
                if (!isString(m, d)) break;
                if (x.str.empty()) { error(m.line, "\"match\" is empty", d); break; }
                d.match = x.str;
                hasMatch = true;
            } else if (m.key == "port") {
                if (!isString(m, d)) break;
                const bool digitsDotsDashes = std::all_of(x.str.begin(), x.str.end(), [](char c) {
                    return (c >= '0' && c <= '9') || c == '.' || c == '-';
                });
                if (x.str.empty() || x.str.size() > 32 || !digitsDotsDashes) {
                    error(m.line, "\"port\" must be a USB port path such as \"1-1.4\" (bridged's log names it), not " +
                                      quoted(x.str), d);
                    break;
                }
                d.port = x.str;
            } else if (m.key == "enabled") {
                if (x.type != Value::Bool) { error(m.line, "\"enabled\" must be true or false, not " + show(x), d); break; }
                d.enabled = x.b;
                hasEnabled = true;
            } else if (m.key == "mode") {
                if (!isString(m, d)) break;
                if (x.str != "overbridge" && x.str != "class-compliant" && x.str != "sim") {
                    error(m.line, "\"mode\" must be \"overbridge\" or \"class-compliant\", not " + quoted(x.str), d);
                    break;
                }
                d.mode = x.str;
                hasMode = true;
            } else if (m.key == "profile") {
                if (!isString(m, d)) break;
                if (x.str == "low") d.profile = Profile::Low;
                else if (x.str == "safe") d.profile = Profile::Safe;
                else { error(m.line, "\"profile\" must be \"low\" or \"safe\", not " + quoted(x.str), d); break; }
            } else if (m.key == "sources") {
                if (x.type != Value::Array) { error(m.line, "\"sources\" must be an array of names, not " + show(x), d); break; }
                std::set<std::string> names;
                for (const Value& s : x.items) {
                    if (s.type != Value::String || s.str.empty()) {
                        error(s.line, "\"sources\" must hold names in quotes, not " + show(s), d);
                        break;
                    }
                    if (!names.insert(s.str).second) {
                        error(s.line, "\"sources\" names " + quoted(s.str) + " twice", d);
                        break;
                    }
                    d.sources.push_back(s.str);
                }
                if (!d.error.empty()) break;
            } else if (m.key == "name") {
                if (!isString(m, d)) break;
                if (x.str.size() > kMaxName) {
                    error(m.line, "\"name\" is " + std::to_string(x.str.size()) + " bytes long, at most " +
                                      std::to_string(kMaxName), d);
                    break;
                }
                d.name = x.str;
            } else if (m.key == "usb_in_flight" || m.key == "usb_out_flight") {
                if (x.type != Value::Number || x.num != std::floor(x.num) || x.num < 1 || x.num > 4) {
                    warn(m.line, quoted(m.key) + " must be a whole number from 1 to 4, not " +
                                     (x.type == Value::Number ? number(x.num) : show(x)) + "; the default (1) is used", d);
                } else {
                    (m.key == "usb_in_flight" ? d.usb_in_flight : d.usb_out_flight) = int(x.num);
                    flightLine = m.line;
                }
            } else if (m.key == "sim_abort_after_ms") {
                if (x.type != Value::Number || x.num != std::floor(x.num) || x.num < 0 || x.num > 3600000) {
                    error(m.line, "\"sim_abort_after_ms\" must be a whole number of ms, 0 to 3600000, not " + show(x), d);
                    break;
                }
                d.sim_abort_after_ms = int(x.num);
                simLine = m.line; simKey = m.key;
            } else if (m.key == "sim_ignore_sigterm") {
                if (x.type != Value::Bool) {
                    error(m.line, "\"sim_ignore_sigterm\" must be true or false, not " + show(x), d);
                    break;
                }
                d.sim_ignore_sigterm = x.b;
                simLine = m.line; simKey = m.key;
            } else {
                unknown.emplace_back(m.line, m.key);
            }
        }
        if (d.error.empty()) {
            if (!hasMatch) error(v_.line, "\"match\" is missing", d);
            else if (!hasEnabled) error(v_.line, "\"enabled\" is missing", d);
            else if (!hasMode) error(v_.line, "\"mode\" is missing", d);
            else if (simLine && d.mode != "sim") error(simLine, quoted(simKey) + " is for mode \"sim\" only", d);
        }
        if (d.error.empty() && flightLine && d.mode != "overbridge") {
            warn(flightLine, "\"usb_in_flight\" and \"usb_out_flight\" are for mode \"overbridge\" only; ignored", d);
            d.usb_in_flight = d.usb_out_flight = 0;
        }
        if (!d.error.empty()) d.enabled = false;
        return d;
    }

    std::vector<std::pair<int, std::string>> unknown;   // reported by the caller, in file order

private:
    std::string show(const Value& x) const { return x.type == Value::String ? quoted(x.str) : typeName(x.type); }
    bool isString(const Value::Member& m, DeviceConfig& d) {
        if (m.value.type == Value::String) return true;
        error(m.line, quoted(m.key) + " must be a string, not " + show(m.value), d);
        return false;
    }
    static std::string number(double v) {
        char t[32];
        snprintf(t, sizeof t, "%g", v);
        return t;
    }
    // Not fatal: one line, the entry stays as it is.
    void warn(int line, const std::string& what, const DeviceConfig& d) {
        std::string label = "device " + std::to_string(index_ + 1);
        if (!d.match.empty()) label += " (" + quoted(d.match) + ")";
        report_(origin_ + " line " + std::to_string(line) + ": " + label + ": " + what);
    }
    void error(int line, const std::string& what, DeviceConfig& d) {
        d.error = what;
        std::string label = "device " + std::to_string(index_ + 1);
        if (!d.match.empty()) label += " (" + quoted(d.match) + ")";
        report_(origin_ + " line " + std::to_string(line) + ": " + label + ": " + what + "; the device is disabled");
    }

    const Value& v_;
    const int index_;
    const std::string& origin_;
    const Report& report_;
};

} // namespace

const DeviceConfig* Config::find(const std::string& serial, const std::string& product, const std::string& port,
                                 bool serial_shared) const {
    // Ruling 54. 1: an entry for the device's port (by serial or product); 2: by serial, if no other plugged device
    // has it; 3: by product. Entries for another port never.
    if (!port.empty())
        for (const DeviceConfig& d : devices)
            if (d.port == port && (d.matchesSerial(serial) || d.matchesProduct(product))) return &d;
    if (!serial_shared)
        for (const DeviceConfig& d : devices)
            if (d.port.empty() && d.matchesSerial(serial)) return &d;
    for (const DeviceConfig& d : devices)
        if (d.port.empty() && d.matchesProduct(product)) return &d;
    return nullptr;
}

Config parseConfig(const std::string& text, const Report& report, const std::string& origin) {
    Config c;
    Value root;
    std::string err;
    int errLine = 0;
    auto whole = [&](int line, const std::string& what) {
        report(origin + " line " + std::to_string(line) + ": " + what + "; no devices are served");
    };
    if (!Reader(text).parse(root, err, errLine)) { whole(errLine, err); return c; }
    if (root.type != Value::Object) { whole(root.line, std::string("the file must be an object, not ") + typeName(root.type)); return c; }

    const Value* devices = nullptr;
    std::vector<std::pair<int, std::string>> unknown;
    for (const Value::Member& m : root.members) {
        if (m.key == "devices") {
            if (devices) { whole(m.line, "\"devices\" is given twice"); return c; }
            if (m.value.type != Value::Array) {
                whole(m.line, std::string("\"devices\" must be an array, not ") + typeName(m.value.type));
                return c;
            }
            devices = &m.value;
        } else {
            unknown.emplace_back(m.line, m.key);
        }
    }
    for (const auto& [line, key] : unknown)
        report(origin + " line " + std::to_string(line) + ": unknown key " + quoted(key) + " ignored");
    if (!devices) { whole(root.line, "no \"devices\" array"); return c; }

    for (size_t i = 0; i < devices->items.size(); ++i) {
        const Value& e = devices->items[i];
        if (e.type != Value::Object) {
            report(origin + " line " + std::to_string(e.line) + ": device " + std::to_string(i + 1) +
                   " must be an object, not " + typeName(e.type) + "; ignored");
            continue;
        }
        EntryReader r(e, int(i), origin, report);
        c.devices.push_back(r.read());
        for (const auto& [line, key] : r.unknown)
            report(origin + " line " + std::to_string(line) + ": device " + std::to_string(i + 1) + ": unknown key " +
                   quoted(key) + " ignored");
    }
    return c;
}

Config loadConfig(const std::string& path, const Report& report) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        report(path + ": " + (errno == ENOENT ? std::string("not found") : std::string(strerror(errno))) +
               "; no devices are served");
        return {};
    }
    std::stringstream s;
    s << f.rdbuf();
    if (f.bad()) { report(path + ": cannot be read; no devices are served"); return {}; }
    return parseConfig(s.str(), report, path);
}

} // namespace bridge
