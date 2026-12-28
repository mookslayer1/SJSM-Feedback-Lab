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
    std::string source;      // auto | tap | click | howl
    std::string status;      // pending | confirmed | rejected
    float gainDb = 0;        // app gain at the time
    int group = -1;          // events at the same moment share a group (v3.0+)
    std::string note;        // flags separated by ';' e.g. app_silent;mic_clipped (v3.0+)

    bool hasFlag (const char* flag) const { return note.find (flag) != std::string::npos; }

    // v4.4: an event timed at the START of a build-up can carry the moment the ring
    // became obvious, as the note flag "obvious=<seconds>". Training treats the whole
    // stretch from the build-up to the obvious moment as feedback, and the report
    // scores warnings against both. Returns t when there is no such flag.
    double obviousT() const
    {
        auto p = note.find ("obvious=");
        if (p == std::string::npos) return t;
        try { double v = std::stod (note.substr (p + 8)); return v >= t ? v : t; } catch (...) { return t; }
    }
    bool isHuman() const { return source == "tap" || source == "click"; }
};

inline bool saveEvents (const std::string& path, const std::vector<Event>& ev)
{
    std::ofstream f (path);
    if (! f) return false;
    f << "time_s,freq_hz,source,status,gain_db,group,note\n";
    char line[512];
    for (auto& e : ev)
    {
        std::snprintf (line, sizeof (line), "%.4f,%.2f,%s,%s,%.2f,%d,%s\n", e.t, e.freqHz, e.source.c_str(), e.status.c_str(), e.gainDb, e.group, e.note.c_str());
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
        while (! line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        std::stringstream ss (line);
        std::string a, b, c, d, e, g, n;
        if (! std::getline (ss, a, ',') || ! std::getline (ss, b, ',') || ! std::getline (ss, c, ',') || ! std::getline (ss, d, ',')) continue;
        std::getline (ss, e, ',');
        std::getline (ss, g, ',');
        std::getline (ss, n);   // note: rest of the line
        Event x;
        try
        {
            x.t = std::stod (a);
            x.freqHz = std::stof (b);
            x.gainDb = e.empty() ? 0.0f : std::stof (e);
            x.group = g.empty() ? -1 : std::stoi (g);
        }
        catch (...) { continue; }
        x.source = c;
        x.status = d;
        x.note = n;
        while (! x.status.empty() && x.status.back() == ' ') x.status.pop_back();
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
