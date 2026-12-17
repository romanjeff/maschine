// The log of a command-line program, in place of io/Log.cpp: the same lines, on standard output, at once.
#include "core/Events.h"
#include "io/Log.h"
#include "io/LogLine.h"

#include <array>

namespace touchingpads {

struct Log::Worker {};

void Log::start() {}
void Log::stop() {}

void Log::add(Kind, const char *format, va_list args)
{
    static const int64_t start = nowNs();
    std::array<char, kMaxLogText> text;
    vsnprintf(text.data(), text.size(), format, args);
    LogLine line;
    fwrite(line.data(), 1, formatLogLine(line, nowNs() - start, text.data()), stdout);
    fflush(stdout);
}

void Log::line(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    add(Kind::Ordinary, format, args);
    va_end(args);
}

void Log::urgent(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    add(Kind::Urgent, format, args);
    va_end(args);
}

} // namespace touchingpads
