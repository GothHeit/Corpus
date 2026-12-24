#include "../include/video_marks.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

bool is_valid_mark_time(double seconds)
{
    return std::isfinite(seconds) && seconds >= 0.0;
}

/// Turns runs of spaces and control characters into one space, drops them from both ends, and stops after
/// max_note_length characters.
static std::string clean_note(const std::string &text)
{
    std::string out;
    bool gap = false;
    int length = 0;
    for(char c : text)
    {
        unsigned char byte = static_cast<unsigned char>(c);
        if(byte <= ' ' || byte == 0x7F)
        {
            gap = !out.empty();
            continue;
        }
        // Continuation bytes belong to a character already counted, so the cut never falls inside one.
        if((byte & 0xC0) != 0x80)
        {
            length += gap ? 2 : 1;
            if(length > max_note_length)
            {
                break;
            }
        }
        if(gap)
        {
            out += ' ';
        }
        gap = false;
        out += c;
    }
    return out;
}

std::vector<video_mark> normalize_marks(std::vector<video_mark> marks)
{
    marks.erase(std::remove_if(marks.begin(), marks.end(),
        [](const video_mark &m) { return !is_valid_mark_time(m.time); }), marks.end());
    std::stable_sort(marks.begin(), marks.end(),
        [](const video_mark &a, const video_mark &b) { return a.time < b.time; });
    std::vector<video_mark> out;
    out.reserve(marks.size());
    for(video_mark &m : marks)
    {
        m.note = clean_note(m.note);
        if(out.empty() || out.back().time != m.time)
        {
            out.push_back(std::move(m));
        }
        else if(out.back().note.empty())
        {
            out.back().note = std::move(m.note);
        }
    }
    return out;
}

int mark_near(const std::vector<video_mark> &marks, double time, double reach)
{
    int best = -1;
    double distance = reach;
    for(std::size_t i = 0; i < marks.size(); i++)
    {
        double d = std::fabs(marks[i].time - time);
        if(d < distance || (best < 0 && d <= distance))
        {
            best = static_cast<int>(i);
            distance = d;
        }
    }
    return best;
}

int next_mark(const std::vector<video_mark> &marks, double time, double slack)
{
    for(std::size_t i = 0; i < marks.size(); i++)
    {
        if(marks[i].time > time + slack)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int previous_mark(const std::vector<video_mark> &marks, double time, double slack)
{
    for(std::size_t i = marks.size(); i-- > 0;)
    {
        if(marks[i].time < time - slack)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::string frame_file_name(const std::string &video_path, double seconds)
{
    // By hand, as the path may use either slash whatever the system building this.
    std::size_t slash = video_path.find_last_of("/\\");
    std::string name = video_path.substr(slash == std::string::npos ? 0 : slash + 1);
    std::size_t dot = name.rfind('.');
    if(dot != std::string::npos && dot > 0)
    {
        name.erase(dot);
    }
    const std::size_t most = 180;
    if(name.size() > most)
    {
        std::size_t end = most;
        while(end > 0 && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80)
        {
            end--;
        }
        name.erase(end);
    }

    // The bound keeps the cast defined for any time; no video is that long.
    long long ms = is_valid_mark_time(seconds) ? std::llround(std::min(seconds, 1.0e9) * 1000.0) : 0;
    char time[48];
    std::snprintf(time, sizeof(time), "%02lld.%02lld.%02lld.%03lld", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
    return name + (name.empty() ? "" : " ") + time + ".png";
}
