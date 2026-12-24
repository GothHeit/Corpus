#ifndef FILE_HPP
#define FILE_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "audio_tags.hpp"
#include "video_marks.hpp"

class tag;

/// @brief How far a document (a PDF, a comic, a book) has been read, to open it where reading stopped.
struct reading_progress
{
    std::int64_t position = 0;  // where reading stopped: for paged files, the page index from 0
    std::int64_t length = 0;    // how many positions there are (the page count), or 0 if unknown
    std::string location;       // where to resume in a file without fixed pages (an EPUB), as its reader writes it, or ""
    std::int64_t last_read = 0; // when it was last read, in seconds since 1970 (UTC)
};

class file
{
    std::string path;
    std::string search_path; // the path folded for searches (see fold_search), so a search doesn't fold it again
    std::vector<tag*> tags;
    std::int64_t db_id = 0;
    std::string identity;
    std::unique_ptr<reading_progress> progress; // only for files that were read
    std::unique_ptr<audio_tags> audio;          // only for files whose own tags were read (see library::set_audio_tags)
    std::unique_ptr<std::vector<video_mark>> marks; // only for videos with marks (see library::set_marks)
    std::unique_ptr<frame_source> source;       // only for pictures saved from a video (see library::set_frame_source)

    void remove_tag_unreciprocated(tag* t);

public:

    friend class tag;
    friend class library;

    explicit file(const std::string &patt);

    void set_path(const std::string &a);
    const std::string& get_path() const;
    const std::string& get_search_path() const;
    const std::vector<tag*>& get_tags() const;

    std::int64_t get_db_id() const;
    void set_db_id(std::int64_t id);

    const std::string& get_identity() const;
    void set_identity(const std::string &id);

    const reading_progress* get_progress() const;
    void set_progress(const reading_progress &p);
    void clear_progress();

    /// What the file's own tags say (title, artist, album), or nullptr if they were never read. A file with no tags
    /// has an entry with empty strings, so it is not read again.
    const audio_tags* get_audio() const;
    void set_audio(const audio_tags &a);

    /// The marks on a video, sorted by time; empty for a file with none.
    const std::vector<video_mark>& get_marks() const;
    void set_marks(std::vector<video_mark> m);

    /// The video and time this picture was saved from, or nullptr if it isn't a saved frame.
    const frame_source* get_frame_source() const;
    void set_frame_source(const frame_source &s);

    void add_tag(tag *t);
    void remove_tag(tag *t);

    bool tagged(const tag *t) const;

    bool operator==(const file &b) const;
    bool operator!=(const file &b) const;

    void unlink_from_tags();
    ~file();
};

#endif