#ifndef DATABASE_HPP
#define DATABASE_HPP

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;
struct reading_progress;
struct audio_tags;
struct tag_attrs;
struct board_item;
struct video_mark;
struct frame_source;
class board;

class file;
class library;

/// A SQLite database holding a library: files, tags, links, reading progress and watched folders.
class database
{
    enum statement
    {
        insert_file_stmt,
        restore_file_stmt,
        set_identity_stmt,
        move_file_stmt,
        insert_tag_stmt,
        rename_tag_stmt,
        link_stmt,
        unlink_stmt,
        delete_file_stmt,
        delete_tag_stmt,
        set_progress_stmt,
        clear_progress_stmt,
        set_audio_stmt,
        set_tag_attrs_stmt,
        clear_tag_attrs_stmt,
        insert_board_stmt,
        rename_board_stmt,
        set_board_query_stmt,
        delete_board_stmt,
        set_board_item_stmt,
        delete_board_item_stmt,
        clear_marks_stmt,
        insert_mark_stmt,
        set_frame_source_stmt,
        clear_frame_source_stmt,
        watch_folder_stmt,
        unwatch_folder_stmt,
        ignore_file_stmt,
        unignore_file_stmt,
        statement_count
    };

    sqlite3* handle = nullptr;
    sqlite3_stmt* statements[statement_count] = {};
    int version = 0;
    bool read_only = false;
    std::string error;

    sqlite3_stmt* prepare(statement s, const char *sql);
    bool exec(const char *sql);
    bool has_column(const char *table, const char *column);
    bool add_board_frame();
    bool add_audio_genre();
    bool read_version();
    bool fail();
    bool migrate();
    bool merge_rows(const std::unordered_map<std::int64_t, file*> &files, const std::vector<std::int64_t> &extra_rows,
        const std::vector<file*> &renamed);
    bool merge_tag_rows(const std::vector<std::pair<std::int64_t, std::int64_t>> &extra_rows);

    public:

    static const int schema_version = 3;

    database() = default;
    database(const database&) = delete;
    database& operator=(const database&) = delete;

    bool open(const std::filesystem::path &path);
    bool open(const std::string &utf8_path);
    bool open(const char *utf8_path);
    // An existing catalog, read only: nothing is ever written to it (see the definition).
    bool open_read_only(const std::filesystem::path &path);
    void close();
    bool is_open() const;

    bool is_new() const;
    bool create_schema();

    bool begin();
    bool commit();
    void rollback();

    // A group of writes that succeeds or fails as a whole, inside or outside begin/commit (outside, release
    // commits it). undo_savepoint takes back everything since savepoint and ends it.
    bool savepoint();
    bool release_savepoint();
    void undo_savepoint();

    std::int64_t insert_file(const std::string &path, const std::string &identity = "");
    std::int64_t restore_file(std::int64_t id, const std::string &path, const std::string &identity);
    bool set_identity(std::int64_t id, const std::string &identity);
    bool move_file(std::int64_t id, const std::string &path, const std::string &identity);
    std::int64_t insert_tag(const std::string &name);
    bool rename_tag(std::int64_t id, const std::string &name);
    bool link(std::int64_t file_id, std::int64_t tag_id);
    bool unlink(std::int64_t file_id, std::int64_t tag_id);
    bool delete_file(std::int64_t id);
    bool delete_tag(std::int64_t id);
    bool set_progress(std::int64_t file_id, const reading_progress &p);
    bool clear_progress(std::int64_t file_id);
    bool set_audio_tags(std::int64_t file_id, const audio_tags &a);
    bool set_tag_attrs(std::int64_t tag_id, const tag_attrs &a);
    std::int64_t insert_board(const std::string &name, const std::string &query);
    bool rename_board(std::int64_t id, const std::string &name);
    bool set_board_query(std::int64_t id, const std::string &query);
    bool delete_board(std::int64_t id);
    bool set_board_item(std::int64_t board_id, const board_item &item);
    bool delete_board_item(std::int64_t board_id, std::int64_t file_id);
    bool set_marks(std::int64_t file_id, const std::vector<video_mark> &marks);
    bool set_frame_source(std::int64_t file_id, const frame_source &source);
    bool watch_folder(const std::string &path);
    bool unwatch_folder(const std::string &path);
    bool ignore_file(const std::string &path, const std::string &identity);
    bool unignore_file(const std::string &path);

    bool load(library &lib);

    // The marks on one file, by its path, without loading the library: for the second window, which has no
    // catalog of its own and opens the main window's read only. None when the file isn't in it; false on an error.
    bool read_marks(const std::string &path, std::vector<video_mark> &marks);

    // The same for the video a saved frame came from: empty for any other file.
    bool read_frame_source(const std::string &path, frame_source &source);

    // Whether the database holds any file or tag.
    bool has_content();

    // A consistent copy in a new file (SQLite online backup: safe while in use, plain single file, not WAL).
    // Call outside begin/commit. Replaces an existing file.
    bool backup_to(const std::filesystem::path &dest);

    // The schema version stored in a database file, read without opening it for writing (so without upgrading it):
    // 0 when the file is missing, is not a database or has no Corpus tables yet.
    static int file_version(const std::filesystem::path &file);

    // A consistent single-file copy of a database file that is not open here (the backup_to of a read-only handle).
    // Replaces an existing 'dest'; on false, error says why.
    static bool copy_file(const std::filesystem::path &source, const std::filesystem::path &dest, std::string &error);

    // Whether a file is a database this build can open: quick_check passes and it has the Corpus tables at a
    // schema version up to schema_version. Opened read-only; on false, error says why.
    static bool verify_file(const std::filesystem::path &file, std::string &error);

    const std::string& last_error() const;
    void set_error(const std::string &message);
    void clear_error();

    ~database();
};

#endif
