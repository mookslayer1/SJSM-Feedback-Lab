#pragma once
// Feedback events and session info, stored as plain text so you can open them
// in Numbers/Excel and they stay readable whatever approach comes later.
#include <string>
#include <vector>
#include <map>
#include <fstream>
#include <sstream>
#include <cstdio>

namespace sjam
{
struct Event
{
    double t = 0;            // seconds from the start of the recording
    float freqHz = 0;
    std::string source;      // auto | tap | howl
    std::string status;      // pending | confirmed | rejected
    float gainDb = 0;        // app gain at the time
};

inline bool saveEvents (const std::string& path, const std::vector<Event>& ev)
{
    std::ofstream f (path);
    if (! f) return false;
    f << "time_s,freq_hz,source,status,gain_db\n";
    char line[256];
    for (auto& e : ev)
    {
        std::snprintf (line, sizeof (line), "%.4f,%.2f,%s,%s,%.2f\n", e.t, e.freqHz, e.source.c_str(), e.status.c_str(), e.gainDb);
        f << line;
    }
    return (bool) f;
}

inline std::vector<Event> loadEvents (const std::string& path)
{
    std::vector<Event> ev;
    std::ifstream f (path);
    std::string line;
    if (! std::getline (f, line)) return ev; // header
    while (std::getline (f, line))
    {
        if (line.empty()) continue;
        std::stringstream ss (line);
        std::string a, b, c, d, e;
        if (! std::getline (ss, a, ',') || ! std::getline (ss, b, ',') || ! std::getline (ss, c, ',') || ! std::getline (ss, d, ',')) continue;
        std::getline (ss, e, ',');
        Event x;
        try
        {
            x.t = std::stod (a);
            x.freqHz = std::stof (b);
            x.gainDb = e.empty() ? 0.0f : std::stof (e);
        }
        catch (...) { continue; }
        x.source = c;
        x.status = d;
        while (! x.status.empty() && (x.status.back() == '\r' || x.status.back() == ' ')) x.status.pop_back();
        ev.push_back (x);
    }
    return ev;
}

// session.txt: key = value lines
using SessionInfo = std::map<std::string, std::string>;

inline bool saveInfo (const std::string& path, const SessionInfo& info)
{
    std::ofstream f (path);
    for (auto& [k, v] : info) f << k << " = " << v << "\n";
    return (bool) f;
}

inline SessionInfo loadInfo (const std::string& path)
{
    SessionInfo info;
    std::ifstream f (path);
    std::string line;
    while (std::getline (f, line))
    {
        auto p = line.find (" = ");
        if (p == std::string::npos) continue;
        std::string v = line.substr (p + 3);
        while (! v.empty() && v.back() == '\r') v.pop_back();
        info[line.substr (0, p)] = v;
    }
    return info;
}
} // namespace sjam
