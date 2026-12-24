#ifndef VIDEO_MARKS_HPP
#define VIDEO_MARKS_HPP

#include <string>
#include <vector>

/// @brief A mark the user left on a video: a moment, and a short note that may be empty. A video has at most one mark
/// at a given time. Saved with the catalog (table file_mark, see library::set_marks).
struct video_mark
{
    double time = 0.0;  // seconds from the start: the time of the frame marked, as the player gave it
    std::string note;   // one line

    bool operator==(const video_mark &o) const { return time == o.time && note == o.note; }
};

/// @brief Where a picture saved from a video came from (table frame_source, see library::set_frame_source). The video is
/// kept by its path, so one outside the library can be named too, and the link outlives taking the video out.
struct frame_source
{
    std::string video;  // empty: the file is not a saved frame
    double time = 0.0;  // seconds from the start of the video

    bool empty() const { return video.empty(); }
    bool operator==(const frame_source &o) const { return video == o.video && time == o.time; }
};

/// Two times this close (seconds) are the same frame: libmpv's exact seek allows itself as much.
constexpr double mark_slack = 0.005;

/// The longest note kept, in characters (Unicode code points).
constexpr int max_note_length = 300;

/// Whether a time can be stored: finite and not negative.
bool is_valid_mark_time(double seconds);

/// The marks as the library keeps them: sorted by time, notes on one line without spaces around them and cut at
/// max_note_length, marks with an invalid time dropped. Of several marks at one time the first stays, with the first note any of them has.
std::vector<video_mark> normalize_marks(std::vector<video_mark> marks);

/// These take sorted marks and return an index, or -1 when there is none.
/// The mark nearest to 'time', at most 'reach' seconds away.
int mark_near(const std::vector<video_mark> &marks, double time, double reach = mark_slack);
/// The first mark after 'time', and the last one before it, by more than 'slack' seconds. While a video plays, a bigger
/// slack going back keeps a press just after a mark from landing on that same mark again.
int next_mark(const std::vector<video_mark> &marks, double time, double slack = mark_slack);
int previous_mark(const std::vector<video_mark> &marks, double time, double slack = mark_slack);

/// The name for a frame saved from a video: "Show 2024.mp4" at 754.567 s gives "Show 2024 00.12.34.567.png". A long
/// video name is cut (never inside a UTF-8 character) so the result stays a valid file name.
std::string frame_file_name(const std::string &video_path, double seconds);

#endif
