//
// The bridge's own log, on stderr: the time of day, and what happened. No keys, numbers of
// the person's, ids or addresses in it, ever: it may be sent on.
#pragma once

#include <string>

void Log(const std::string &s);

// From now on a crash is told there too, with the place in the program where it happened.
void LogCrashes();

// "2.4 s", for what lies between two moments of NowNs.
std::string Span(long long ns);
