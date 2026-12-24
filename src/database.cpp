#include <string>
#include <unordered_map>
#include <vector>

#include "../include/database.hpp"
#include "../include/board.hpp"
#include "../include/file.hpp"
#include "../include/library.hpp"
#include "../include/tag.hpp"
#include "../include/video_marks.hpp"
#include "../third_party/sqlite/sqlite3.h"

static const char *schema_sql =
    "CREATE TABLE files("
    "    id INTEGER PRIMARY KEY,"
    "    path TEXT NOT NULL UNIQUE,"
    "    identity TEXT"
    ");"
    "CREATE TABLE tags("
    "    id INTEGER PRIMARY KEY,"
    "    name TEXT NOT NULL UNIQUE"
    ");"
    "CREATE TABLE file_tags("
    "    file_id INTEGER NOT NULL REFERENCES files(id) ON DELETE CASCADE,"
    "    tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,"
    "    PRIMARY KEY(file_id, tag_id)"
    ") WITHOUT ROWID;"
    "CREATE INDEX file_tags_tag ON file_tags(tag_id);";

// Added in version 3. A file's progress goes with its row: it follows a relink and goes when the file is removed.
static const char *progress_sql =
    "CREATE TABLE reading_progress("
    "    file_id INTEGER PRIMARY KEY REFERENCES files(id) ON DELETE CASCADE,"
    "    position INTEGER NOT NULL,"
    "    length INTEGER NOT NULL,"
    "    location TEXT NOT NULL,"
    "    last_read INTEGER NOT NULL"
    ");";

// The watched folders, and the files removed from one that must not come back (see library::watch_folder), and the
// title, artist, album and genre read from each audio file's own tags (see library::set_audio_tags; genre came
// later, see add_audio_genre), and a tag's note and
// fields (see library::set_tag_attrs), and the boards and where their files sit (see board.hpp), and the marks on
// videos and the video each saved frame came from (see video_marks.hpp). Added after version 3 without changing the
// version: made on open when missing, and older builds simply ignore them.
static const char *watch_sql =
    "CREATE TABLE IF NOT EXISTS audio_tags("
    "    file_id INTEGER PRIMARY KEY REFERENCES files(id) ON DELETE CASCADE,"
    "    title TEXT NOT NULL,"
    "    artist TEXT NOT NULL,"
    "    album TEXT NOT NULL,"
    "    genre TEXT"
    ");"
    "CREATE TABLE IF NOT EXISTS tag_attr("
    "    tag_id INTEGER PRIMARY KEY REFERENCES tags(id) ON DELETE CASCADE,"
    "    note TEXT NOT NULL,"
    "    creator TEXT NOT NULL,"
    "    year TEXT NOT NULL,"
    "    url TEXT NOT NULL,"
    "    taken TEXT NOT NULL,"
    "    refused TEXT NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS board("
    "    id INTEGER PRIMARY KEY,"
    "    name TEXT NOT NULL,"
    "    query TEXT NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS board_item("
    "    board_id INTEGER NOT NULL REFERENCES board(id) ON DELETE CASCADE,"
    "    file_id INTEGER NOT NULL REFERENCES files(id) ON DELETE CASCADE,"
    "    x REAL NOT NULL,"
    "    y REAL NOT NULL,"
    "    scale REAL NOT NULL,"
    "    z INTEGER NOT NULL,"
    "    frame REAL NOT NULL DEFAULT -1,"
    "    PRIMARY KEY(board_id, file_id)"
    ") WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS file_mark("
    "    file_id INTEGER NOT NULL REFERENCES files(id) ON DELETE CASCADE,"
    "    time REAL NOT NULL,"
    "    note TEXT NOT NULL,"
    "    PRIMARY KEY(file_id, time)"
    ") WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS frame_source("
    "    file_id INTEGER PRIMARY KEY REFERENCES files(id) ON DELETE CASCADE,"
    "    video TEXT NOT NULL,"
    "    time REAL NOT NULL"
    ");"
    "CREATE INDEX IF NOT EXISTS frame_source_video ON frame_source(video);"
    // The frames name their video by its path, so they follow it whichever call (or older build) moves the file.
    "CREATE TRIGGER IF NOT EXISTS video_moved AFTER UPDATE OF path ON files WHEN OLD.path <> NEW.path BEGIN"
    "    UPDATE frame_source SET video = NEW.path WHERE video = OLD.path;"
    " END;"
    "CREATE TABLE IF NOT EXISTS watched_folders("
    "    path TEXT PRIMARY KEY"
    ") WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS ignored_files("
    "    path TEXT PRIMARY KEY,"
    "    identity TEXT"
    ") WITHOUT ROWID;";

/// Records the current SQLite error. Always returns false, so callers can "return fail();".
bool database::fail()
{
    error = handle ? sqlite3_errmsg(handle) : "database is not open";
    return false;
}

/// Runs SQL that returns no rows.
bool database::exec(const char *sql)
{
    if(!handle)
        return fail();
    if(sqlite3_exec(handle, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
        return fail();
    return true;
}

/// Returns a cached prepared statement (reset, unbound), or nullptr on error.
sqlite3_stmt* database::prepare(statement s, const char *sql)
{
    if(!handle)
    {
        fail();
        return nullptr;
    }
    if(!statements[s])
    {
        if(sqlite3_prepare_v3(handle, sql, -1, SQLITE_PREPARE_PERSISTENT, &statements[s], nullptr) != SQLITE_OK)
        {
            fail();
            return nullptr;
        }
    }
    return statements[s];
}

/// Reads the schema version stored in the file.
bool database::read_version()
{
    sqlite3_stmt *st = nullptr;
    if(sqlite3_prepare_v2(handle, "PRAGMA user_version;", -1, &st, nullptr) != SQLITE_OK)
    {
        return fail();
    }
    version = sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int(st, 0) : 0;
    sqlite3_finalize(st);
    return true;
}

/// Upgrades an older database to the current schema in one transaction; on failure the file is untouched.
bool database::migrate()
{
    if(!begin())
        return false;
    // Another program may have upgraded it while this one waited for the lock.
    if(!read_version())
    {
        rollback();
        return false;
    }
    // Version 2: the file system identity of each file, to find it again after it is moved or renamed.
    // Files stored before have none until it is recorded (see library::record_identities).
    if(version == 1)
    {
        if(!exec("ALTER TABLE files ADD COLUMN identity TEXT; PRAGMA user_version = 2;"))
        {
            rollback();
            return false;
        }
        version = 2;
    }
    // Version 3: how far each file was read.
    if(version == 2)
    {
        if(!exec(progress_sql) || !exec("PRAGMA user_version = 3;"))
        {
            rollback();
            return false;
        }
        version = 3;
    }
    if(!commit())
    {
        rollback();
        return false;
    }
    return read_version();
}

/// Opens or creates the database file. Tables are made separately (see is_new, create_schema).
bool database::open(const std::filesystem::path &path)
{
    // SQLite takes UTF-8 on every platform, so accented paths also work on Windows.
    return open(path.u8string());
}

/// open() for a path already in UTF-8.
bool database::open(const std::string &utf8_path)
{
    close();
    if(sqlite3_open_v2(utf8_path.c_str(), &handle, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK)
    {
        fail();
        close();
        return false;
    }
    sqlite3_busy_timeout(handle, 2000);

    if(!exec("PRAGMA foreign_keys = ON; PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL;"))
    {
        close();
        return false;
    }

    if(!read_version())
    {
        close();
        return false;
    }
    if(version > schema_version)
    {
        error = "database was made by a newer version of Corpus";
        close();
        return false;
    }
    if(version != 0 && version < schema_version && !migrate())
    {
        close();
        return false;
    }
    if(version != 0 && (!exec(watch_sql) || !add_board_frame() || !add_audio_genre()))
    {
        close();
        return false;
    }
    return true;
}

/// Whether a table has a column (false too when the table is missing or the query fails).
bool database::has_column(const char *table, const char *column)
{
    sqlite3_stmt *st = nullptr;
    if(sqlite3_prepare_v2(handle, "SELECT 1 FROM pragma_table_info(?1) WHERE name = ?2;", -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, table, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, column, -1, SQLITE_STATIC);
    bool has = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    return has;
}

/// Adds board_item.frame to a catalog made before it existed (the paused frame of a video on a board).
bool database::add_board_frame()
{
    return has_column("board_item", "frame") || exec("ALTER TABLE board_item ADD COLUMN frame REAL NOT NULL DEFAULT -1;");
}

/// Adds audio_tags.genre to a catalog made before it existed. NULL in the rows already there, which load reads as
/// "read the song again"; older builds leave it NULL in the rows they write, which works the same way.
bool database::add_audio_genre()
{
    return has_column("audio_tags", "genre") || exec("ALTER TABLE audio_tags ADD COLUMN genre TEXT;");
}

/// Opens an existing catalog read only, for a reader beside the window that owns it (Corpus --export-music): no
/// journal switch, no migration, no table made, and load leaves the rows it would tidy alone. Only the schema
/// version this build writes is taken, since an older one would need the migration a read-only file can't have.
bool database::open_read_only(const std::filesystem::path &path)
{
    close();
    if(sqlite3_open_v2(path.u8string().c_str(), &handle, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK)
    {
        fail();
        close();
        return false;
    }
    sqlite3_busy_timeout(handle, 2000);
    read_only = true;
    if(!read_version())
    {
        close();
        return false;
    }
    if(version != schema_version)
    {
        error = version == 0 ? "not a Corpus catalog" : version > schema_version
            ? "database was made by a newer version of Corpus" : "database needs to be opened by Corpus once first";
        close();
        return false;
    }
    return true;
}

/// Disambiguates open("corpus.db") between the path and string overloads.
bool database::open(const char *utf8_path)
{
    return open(std::string(utf8_path));
}

void database::close()
{
    for(sqlite3_stmt *&st : statements)
    {
        sqlite3_finalize(st);
        st = nullptr;
    }
    sqlite3_close(handle);
    handle = nullptr;
    version = 0;
    read_only = false;
}

bool database::is_open() const
{
    return handle != nullptr;
}

/// True if the tables still have to be created.
bool database::is_new() const
{
    return version == 0;
}

/// Creates the tables and stamps the schema version. Run it in the same transaction as the first import, so a
/// crash halfway leaves the database new.
bool database::create_schema()
{
    std::string stamp = "PRAGMA user_version = " + std::to_string(schema_version) + ";";
    if(!exec(schema_sql) || !exec(progress_sql) || !exec(watch_sql) || !exec(stamp.c_str()))
        return false;
    version = schema_version;
    return true;
}

bool database::begin()
{
    return exec("BEGIN IMMEDIATE;");
}

bool database::commit()
{
    if(exec("COMMIT;"))
        return true;
    // Some failures (a full disk, an I/O error) make SQLite roll the transaction back on its own,
    // undoing a create_schema() in it. Re-read the version so the database reports it is new again.
    if(handle && sqlite3_get_autocommit(handle))
    {
        std::string commit_error = error;
        read_version();
        error = commit_error;
    }
    return false;
}

bool database::savepoint()
{
    return exec("SAVEPOINT corpus_batch;");
}

bool database::release_savepoint()
{
    if(exec("RELEASE corpus_batch;"))
        return true;
    undo_savepoint();
    return false;
}

void database::undo_savepoint()
{
    if(handle && !sqlite3_get_autocommit(handle))
    {
        std::string keep = error;
        sqlite3_exec(handle, "ROLLBACK TO corpus_batch; RELEASE corpus_batch;", nullptr, nullptr, nullptr);
        error = keep;
    }
}

void database::rollback()
{
    if(handle && !sqlite3_get_autocommit(handle))
    {
        sqlite3_exec(handle, "ROLLBACK;", nullptr, nullptr, nullptr);
        // A rolled back create_schema() leaves the database new again.
        read_version();
    }
}

/// Binds a file identity, or NULL if empty.
static void bind_identity(sqlite3_stmt *st, int index, const std::string &identity)
{
    if(identity.empty())
        sqlite3_bind_null(st, index);
    else
        sqlite3_bind_text(st, index, identity.data(), static_cast<int>(identity.size()), SQLITE_STATIC);
}

/// Stores a file path or finds it. An empty identity doesn't replace a stored one. Returns the row id, 0 on error.
std::int64_t database::insert_file(const std::string &path, const std::string &identity)
{
    sqlite3_stmt *st = prepare(insert_file_stmt,
        "INSERT INTO files(path, identity) VALUES(?1, ?2) ON CONFLICT(path) DO UPDATE SET path = excluded.path,"
        " identity = COALESCE(excluded.identity, identity) RETURNING id;");
    if(!st)
        return 0;
    sqlite3_bind_text(st, 1, path.data(), static_cast<int>(path.size()), SQLITE_STATIC);
    bind_identity(st, 2, identity);
    std::int64_t id = sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int64(st, 0) : 0;
    if(!id)
        fail();
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return id;
}

/// Stores a file again under its old row id so it keeps its place in the add order. Returns the id (a new one if
/// taken), 0 on error.
std::int64_t database::restore_file(std::int64_t id, const std::string &path, const std::string &identity)
{
    if(id <= 0)
        return insert_file(path, identity);
    sqlite3_stmt *st = prepare(restore_file_stmt, "INSERT OR IGNORE INTO files(id, path, identity) VALUES(?1, ?2, ?3);");
    if(!st)
        return 0;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_text(st, 2, path.data(), static_cast<int>(path.size()), SQLITE_STATIC);
    bind_identity(st, 3, identity);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    bool inserted = ok && sqlite3_changes(handle) == 1;
    if(!ok)
        fail();
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    if(!ok)
        return 0;
    return inserted ? id : insert_file(path, identity);
}

/// Stores a tag name or finds it. Returns the row id, 0 on error.
std::int64_t database::insert_tag(const std::string &name)
{
    sqlite3_stmt *st = prepare(insert_tag_stmt,
        "INSERT INTO tags(name) VALUES(?1) ON CONFLICT(name) DO UPDATE SET name = excluded.name RETURNING id;");
    if(!st)
        return 0;
    sqlite3_bind_text(st, 1, name.data(), static_cast<int>(name.size()), SQLITE_STATIC);
    std::int64_t id = sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int64(st, 0) : 0;
    if(!id)
        fail();
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return id;
}

/// Records a stored file's identity ("" forgets it).
bool database::set_identity(std::int64_t id, const std::string &identity)
{
    sqlite3_stmt *st = prepare(set_identity_stmt, "UPDATE files SET identity = ?2 WHERE id = ?1;");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, id);
    bind_identity(st, 2, identity);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return ok;
}

/// Gives a stored file a new path and identity, keeping its row and tags. Fails if the path is taken.
bool database::move_file(std::int64_t id, const std::string &path, const std::string &identity)
{
    sqlite3_stmt *st = prepare(move_file_stmt, "UPDATE files SET path = ?2, identity = ?3 WHERE id = ?1;");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_text(st, 2, path.data(), static_cast<int>(path.size()), SQLITE_STATIC);
    bind_identity(st, 3, identity);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return ok;
}

bool database::rename_tag(std::int64_t id, const std::string &name)
{
    sqlite3_stmt *st = prepare(rename_tag_stmt, "UPDATE tags SET name = ?2 WHERE id = ?1;");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_text(st, 2, name.data(), static_cast<int>(name.size()), SQLITE_STATIC);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return ok;
}

/// Links a file to a tag.
bool database::link(std::int64_t file_id, std::int64_t tag_id)
{
    sqlite3_stmt *st = prepare(link_stmt, "INSERT OR IGNORE INTO file_tags(file_id, tag_id) VALUES(?1, ?2);");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, file_id);
    sqlite3_bind_int64(st, 2, tag_id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    return ok;
}

/// Unlinks a file from a tag.
bool database::unlink(std::int64_t file_id, std::int64_t tag_id)
{
    sqlite3_stmt *st = prepare(unlink_stmt, "DELETE FROM file_tags WHERE file_id = ?1 AND tag_id = ?2;");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, file_id);
    sqlite3_bind_int64(st, 2, tag_id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    return ok;
}

/// Deletes a file row; its links cascade.
bool database::delete_file(std::int64_t id)
{
    sqlite3_stmt *st = prepare(delete_file_stmt, "DELETE FROM files WHERE id = ?1;");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    return ok;
}

/// Deletes a tag row; its links cascade.
bool database::delete_tag(std::int64_t id)
{
    sqlite3_stmt *st = prepare(delete_tag_stmt, "DELETE FROM tags WHERE id = ?1;");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    return ok;
}

/// Records how far a stored file was read, replacing the old record.
bool database::set_progress(std::int64_t file_id, const reading_progress &p)
{
    sqlite3_stmt *st = prepare(set_progress_stmt,
        "INSERT OR REPLACE INTO reading_progress(file_id, position, length, location, last_read) VALUES(?1, ?2, ?3, ?4, ?5);");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, file_id);
    sqlite3_bind_int64(st, 2, p.position);
    sqlite3_bind_int64(st, 3, p.length);
    sqlite3_bind_text(st, 4, p.location.data(), static_cast<int>(p.location.size()), SQLITE_STATIC);
    sqlite3_bind_int64(st, 5, p.last_read);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return ok;
}

/// Forgets how far a stored file was read.
bool database::clear_progress(std::int64_t file_id)
{
    sqlite3_stmt *st = prepare(clear_progress_stmt, "DELETE FROM reading_progress WHERE file_id = ?1;");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, file_id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    return ok;
}

/// Stores what a file's own audio tags say, replacing the old record.
bool database::set_audio_tags(std::int64_t file_id, const audio_tags &a)
{
    sqlite3_stmt *st = prepare(set_audio_stmt,
        "INSERT OR REPLACE INTO audio_tags(file_id, title, artist, album, genre) VALUES(?1, ?2, ?3, ?4, ?5);");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, file_id);
    sqlite3_bind_text(st, 2, a.title.data(), static_cast<int>(a.title.size()), SQLITE_STATIC);
    sqlite3_bind_text(st, 3, a.artist.data(), static_cast<int>(a.artist.size()), SQLITE_STATIC);
    sqlite3_bind_text(st, 4, a.album.data(), static_cast<int>(a.album.size()), SQLITE_STATIC);
    // A record never read for its genre (restored by an undo before the scan reached it) stays that way.
    if(a.outdated)
        sqlite3_bind_null(st, 5);
    else
        sqlite3_bind_text(st, 5, a.genre.data(), static_cast<int>(a.genre.size()), SQLITE_STATIC);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return ok;
}

/// Stores a tag's note and fields, replacing the old record; empty ones delete the row.
bool database::set_tag_attrs(std::int64_t tag_id, const tag_attrs &a)
{
    sqlite3_stmt *st;
    if(a.empty())
    {
        st = prepare(clear_tag_attrs_stmt, "DELETE FROM tag_attr WHERE tag_id = ?1;");
        if(!st)
            return false;
        sqlite3_bind_int64(st, 1, tag_id);
    }
    else
    {
        st = prepare(set_tag_attrs_stmt,
            "INSERT OR REPLACE INTO tag_attr(tag_id, note, creator, year, url, taken, refused) "
            "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7);");
        if(!st)
            return false;
        sqlite3_bind_int64(st, 1, tag_id);
        const std::string *fields[] = {&a.note, &a.creator, &a.year, &a.url, &a.taken, &a.refused};
        for(int i = 0; i < 6; ++i)
            sqlite3_bind_text(st, 2 + i, fields[i]->data(), static_cast<int>(fields[i]->size()), SQLITE_STATIC);
    }
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return ok;
}

/// Runs a cached statement with one or two text values, no rows returned.
static bool run_text(sqlite3_stmt *st, const std::string &a, const std::string *b)
{
    sqlite3_bind_text(st, 1, a.data(), static_cast<int>(a.size()), SQLITE_STATIC);
    if(b)
        bind_identity(st, 2, *b);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return ok;
}

/// Makes a board and returns its row id, or 0.
std::int64_t database::insert_board(const std::string &name, const std::string &query)
{
    sqlite3_stmt *st = prepare(insert_board_stmt, "INSERT INTO board(name, query) VALUES(?1, ?2);");
    if(!st)
        return 0;
    sqlite3_bind_text(st, 1, name.data(), static_cast<int>(name.size()), SQLITE_STATIC);
    sqlite3_bind_text(st, 2, query.data(), static_cast<int>(query.size()), SQLITE_STATIC);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return ok ? sqlite3_last_insert_rowid(handle) : 0;
}

/// Runs a board statement of the form "UPDATE ... SET column = ?2 WHERE id = ?1".
static bool update_board_text(sqlite3_stmt *st, std::int64_t id, const std::string &text)
{
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_text(st, 2, text.data(), static_cast<int>(text.size()), SQLITE_STATIC);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return ok;
}

bool database::rename_board(std::int64_t id, const std::string &name)
{
    sqlite3_stmt *st = prepare(rename_board_stmt, "UPDATE board SET name = ?2 WHERE id = ?1;");
    return st && (update_board_text(st, id, name) || fail());
}

bool database::set_board_query(std::int64_t id, const std::string &query)
{
    sqlite3_stmt *st = prepare(set_board_query_stmt, "UPDATE board SET query = ?2 WHERE id = ?1;");
    return st && (update_board_text(st, id, query) || fail());
}

/// Deletes a board; its items cascade.
bool database::delete_board(std::int64_t id)
{
    sqlite3_stmt *st = prepare(delete_board_stmt, "DELETE FROM board WHERE id = ?1;");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    return ok;
}

/// Places a file on a board, or moves it (replaces the old position).
bool database::set_board_item(std::int64_t board_id, const board_item &item)
{
    sqlite3_stmt *st = prepare(set_board_item_stmt,
        "INSERT OR REPLACE INTO board_item(board_id, file_id, x, y, scale, z, frame) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7);");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, board_id);
    sqlite3_bind_int64(st, 2, item.file_id);
    sqlite3_bind_double(st, 3, item.x);
    sqlite3_bind_double(st, 4, item.y);
    sqlite3_bind_double(st, 5, item.scale);
    sqlite3_bind_int(st, 6, item.z);
    sqlite3_bind_double(st, 7, item.frame);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    return ok;
}

/// Takes a file back off a board (it returns to the tray).
bool database::delete_board_item(std::int64_t board_id, std::int64_t file_id)
{
    sqlite3_stmt *st = prepare(delete_board_item_stmt, "DELETE FROM board_item WHERE board_id = ?1 AND file_id = ?2;");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, board_id);
    sqlite3_bind_int64(st, 2, file_id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    return ok;
}

/// Replaces the marks on a file, all or none.
bool database::set_marks(std::int64_t file_id, const std::vector<video_mark> &marks)
{
    sqlite3_stmt *clear = prepare(clear_marks_stmt, "DELETE FROM file_mark WHERE file_id = ?1;");
    sqlite3_stmt *insert = prepare(insert_mark_stmt, "INSERT INTO file_mark(file_id, time, note) VALUES(?1, ?2, ?3);");
    if(!clear || !insert || !savepoint())
        return false;
    sqlite3_bind_int64(clear, 1, file_id);
    bool ok = sqlite3_step(clear) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(clear);
    for(std::size_t i = 0; ok && i < marks.size(); i++)
    {
        sqlite3_bind_int64(insert, 1, file_id);
        sqlite3_bind_double(insert, 2, marks[i].time);
        sqlite3_bind_text(insert, 3, marks[i].note.data(), static_cast<int>(marks[i].note.size()), SQLITE_STATIC);
        ok = sqlite3_step(insert) == SQLITE_DONE;
        if(!ok)
            fail();
        sqlite3_reset(insert);
        sqlite3_clear_bindings(insert);
    }
    if(!ok)
    {
        undo_savepoint();
        return false;
    }
    return release_savepoint();
}

/// Stores the video and time a saved frame came from, replacing the old record; an empty source deletes the row.
bool database::set_frame_source(std::int64_t file_id, const frame_source &source)
{
    sqlite3_stmt *st;
    if(source.empty())
        st = prepare(clear_frame_source_stmt, "DELETE FROM frame_source WHERE file_id = ?1;");
    else
        st = prepare(set_frame_source_stmt, "INSERT OR REPLACE INTO frame_source(file_id, video, time) VALUES(?1, ?2, ?3);");
    if(!st)
        return false;
    sqlite3_bind_int64(st, 1, file_id);
    if(!source.empty())
    {
        sqlite3_bind_text(st, 2, source.video.data(), static_cast<int>(source.video.size()), SQLITE_STATIC);
        sqlite3_bind_double(st, 3, source.time);
    }
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if(!ok)
        fail();
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return ok;
}

/// A mark from a row holding its time and note, in that order from 'column'.
static video_mark read_mark(sqlite3_stmt *st, int column)
{
    video_mark m;
    m.time = sqlite3_column_double(st, column);
    if(const char *note = reinterpret_cast<const char*>(sqlite3_column_text(st, column + 1)))
        m.note.assign(note, sqlite3_column_bytes(st, column + 1));
    return m;
}

bool database::read_marks(const std::string &given, std::vector<video_mark> &marks)
{
    const std::string path = stored_path(given);
    marks.clear();
    if(!handle)
        return fail();
    // A catalog from before the marks, opened read only, has no table for them.
    if(!has_column("file_mark", "time"))
        return true;
    sqlite3_stmt *st = nullptr;
    if(sqlite3_prepare_v2(handle, "SELECT time, note FROM file_mark WHERE file_id = (SELECT id FROM files WHERE path = ?1)"
        " ORDER BY time;", -1, &st, nullptr) != SQLITE_OK)
        return fail();
    sqlite3_bind_text(st, 1, path.data(), static_cast<int>(path.size()), SQLITE_STATIC);
    int rc = SQLITE_DONE;
    while((rc = sqlite3_step(st)) == SQLITE_ROW)
        marks.push_back(read_mark(st, 0));
    if(rc != SQLITE_DONE)
        fail();
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool database::read_frame_source(const std::string &given, frame_source &source)
{
    const std::string path = stored_path(given);
    source = frame_source();
    if(!handle)
        return fail();
    if(!has_column("frame_source", "video"))
        return true;
    sqlite3_stmt *st = nullptr;
    if(sqlite3_prepare_v2(handle, "SELECT video, time FROM frame_source WHERE file_id = (SELECT id FROM files WHERE path = ?1);",
        -1, &st, nullptr) != SQLITE_OK)
        return fail();
    sqlite3_bind_text(st, 1, path.data(), static_cast<int>(path.size()), SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if(rc == SQLITE_ROW)
    {
        if(const char *video = reinterpret_cast<const char*>(sqlite3_column_text(st, 0)))
            source.video.assign(video, sqlite3_column_bytes(st, 0));
        source.time = sqlite3_column_double(st, 1);
    }
    else if(rc != SQLITE_DONE)
        fail();
    sqlite3_finalize(st);
    return rc == SQLITE_ROW || rc == SQLITE_DONE;
}

/// Stores a watched folder (no-op if stored).
bool database::watch_folder(const std::string &path)
{
    sqlite3_stmt *st = prepare(watch_folder_stmt, "INSERT OR IGNORE INTO watched_folders(path) VALUES(?1);");
    return st && (run_text(st, path, nullptr) || fail());
}

bool database::unwatch_folder(const std::string &path)
{
    sqlite3_stmt *st = prepare(unwatch_folder_stmt, "DELETE FROM watched_folders WHERE path = ?1;");
    return st && (run_text(st, path, nullptr) || fail());
}

/// Records a file removed from a watched folder, with its identity, so it isn't added back.
bool database::ignore_file(const std::string &path, const std::string &identity)
{
    sqlite3_stmt *st = prepare(ignore_file_stmt, "INSERT OR REPLACE INTO ignored_files(path, identity) VALUES(?1, ?2);");
    return st && (run_text(st, path, &identity) || fail());
}

bool database::unignore_file(const std::string &path)
{
    sqlite3_stmt *st = prepare(unignore_file_stmt, "DELETE FROM ignored_files WHERE path = ?1;");
    return st && (run_text(st, path, nullptr) || fail());
}

/// Merges each extra tag row into the kept one: links move over (a file tagged by both stays tagged once) and
/// the row is deleted. extra_rows holds (kept, extra) pairs.
bool database::merge_tag_rows(const std::vector<std::pair<std::int64_t, std::int64_t>> &extra_rows)
{
    if(extra_rows.empty())
        return true;
    sqlite3_stmt *st = nullptr;
    if(sqlite3_prepare_v2(handle, "UPDATE OR IGNORE file_tags SET tag_id = ?1 WHERE tag_id = ?2;", -1, &st,
        nullptr) != SQLITE_OK)
    {
        fail();
        return false;
    }
    for(const auto &row : extra_rows)
    {
        sqlite3_bind_int64(st, 1, row.first);
        sqlite3_bind_int64(st, 2, row.second);
        if(sqlite3_step(st) != SQLITE_DONE)
        {
            fail();
            sqlite3_finalize(st);
            return false;
        }
        sqlite3_reset(st);
        // The links left are ones the kept row already has: they go with the row (ON DELETE CASCADE).
        if(!delete_tag(row.second))
        {
            sqlite3_finalize(st);
            return false;
        }
    }
    sqlite3_finalize(st);
    return true;
}

/// Merges each extra row into its file's kept row: tag links are unioned, reading progress moves if more recent,
/// the extra row is deleted, and the kept row gets the library's path and identity. files maps every row id read
/// so far to its file, whose db_id is the row that stays.
bool database::merge_rows(const std::unordered_map<std::int64_t, file*> &files,
    const std::vector<std::int64_t> &extra_rows, const std::vector<file*> &renamed)
{
    if(extra_rows.empty() && renamed.empty())
        return true;
    // Each statement takes the kept row as ?1 and the extra row as ?2. Of the two rows' progress, the older one
    // is deleted, then what is left moves unless the kept row has its own (both read at the same time).
    static const char *move_sql[] = {
        "UPDATE OR IGNORE file_tags SET file_id = ?1 WHERE file_id = ?2;",
        "DELETE FROM reading_progress WHERE file_id IN (?1, ?2) AND last_read <"
        " (SELECT MAX(last_read) FROM reading_progress WHERE file_id IN (?1, ?2));",
        "UPDATE OR IGNORE reading_progress SET file_id = ?1 WHERE file_id = ?2;",
        "UPDATE OR IGNORE board_item SET file_id = ?1 WHERE file_id = ?2;",
        "UPDATE OR IGNORE file_mark SET file_id = ?1 WHERE file_id = ?2;",
        "UPDATE OR IGNORE frame_source SET file_id = ?1 WHERE file_id = ?2;",
    };
    const std::size_t move_count = sizeof(move_sql) / sizeof(move_sql[0]);
    sqlite3_stmt *moves[move_count] = {};
    auto finalize = [&moves]()
    {
        for(sqlite3_stmt *st : moves)
            sqlite3_finalize(st);
    };
    for(std::size_t i = 0; i < move_count; i++)
    {
        if(sqlite3_prepare_v2(handle, move_sql[i], -1, &moves[i], nullptr) != SQLITE_OK)
        {
            fail();
            finalize();
            return false;
        }
    }
    for(std::int64_t id : extra_rows)
    {
        for(sqlite3_stmt *st : moves)
        {
            sqlite3_bind_int64(st, 1, files.at(id)->get_db_id());
            sqlite3_bind_int64(st, 2, id);
            if(sqlite3_step(st) != SQLITE_DONE)
            {
                fail();
                finalize();
                return false;
            }
            sqlite3_reset(st);
        }
        // The links left are ones the kept row already has, and the progress left is the older one:
        // they go with the row (ON DELETE CASCADE).
        if(!delete_file(id))
        {
            finalize();
            return false;
        }
    }
    finalize();
    for(file *f : renamed)
    {
        if(!move_file(f->get_db_id(), f->get_path(), f->get_identity()))
            return false;
    }
    return true;
}

/// Reads every file, tag, link and reading progress into the library. Attach the database afterwards, or every
/// row would be written back. Returns whether everything was read.
bool database::load(library &lib)
{
    if(!exec("BEGIN;"))
        return false;

    std::unordered_map<std::int64_t, file*> files;
    std::unordered_map<std::int64_t, tag*> tags;
    sqlite3_stmt *st = nullptr;
    int rc = SQLITE_DONE;

    if(sqlite3_prepare_v2(handle, "SELECT id, path, identity FROM files ORDER BY id;", -1, &st, nullptr) != SQLITE_OK)
    {
        fail();
        rollback();
        return false;
    }
    // Older builds stored "c:\x" and "C:\x" as two files; the library keeps one (see library::add_file).
    // Fixed once all rows are read.
    std::vector<std::int64_t> extra_rows;
    std::vector<file*> renamed;
    while((rc = sqlite3_step(st)) == SQLITE_ROW)
    {
        std::int64_t id = sqlite3_column_int64(st, 0);
        const char *path = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
        if(!path)
            continue;   // a damaged row with no path: nothing to show
        std::string stored(path, sqlite3_column_bytes(st, 1));
        const char *identity = reinterpret_cast<const char*>(sqlite3_column_text(st, 2));
        file *f = lib.add_file(stored);
        files[id] = f;
        if(f->get_db_id())
        {
            // The same file again: the first row (the oldest) stays, this one is merged into it.
            extra_rows.push_back(id);
            if(identity && f->get_identity().empty())
                f->set_identity(std::string(identity, sqlite3_column_bytes(st, 2)));
            if(renamed.empty() || renamed.back() != f)
                renamed.push_back(f);
            continue;
        }
        f->set_db_id(id);
        if(identity)
            f->set_identity(std::string(identity, sqlite3_column_bytes(st, 2)));
        if(f->get_path() != stored)
            renamed.push_back(f);
    }
    sqlite3_finalize(st);
    if(rc != SQLITE_DONE)
    {
        fail();
        rollback();
        return false;
    }
    if(!read_only && !merge_rows(files, extra_rows, renamed))
    {
        rollback();
        return false;
    }

    if(sqlite3_prepare_v2(handle, "SELECT id, name FROM tags ORDER BY id;", -1, &st, nullptr) != SQLITE_OK)
    {
        fail();
        rollback();
        return false;
    }
    // Tags whose names differ only in case ("Beach" and "beach", from older builds) are one tag to the library:
    // the oldest row keeps its spelling, and the others are merged into it once all rows are read.
    std::vector<std::pair<std::int64_t, std::int64_t>> extra_tags; // kept row, extra row
    while((rc = sqlite3_step(st)) == SQLITE_ROW)
    {
        std::int64_t id = sqlite3_column_int64(st, 0);
        const char *name = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
        tag *t = name ? lib.retrieve_tag(std::string(name, sqlite3_column_bytes(st, 1))) : nullptr;
        if(!t)
            continue;   // a damaged row with no (or no usable) name
        tags[id] = t;
        if(t->get_db_id())
            extra_tags.emplace_back(t->get_db_id(), id);
        else
            t->set_db_id(id);
    }
    sqlite3_finalize(st);
    if(rc != SQLITE_DONE)
    {
        fail();
        rollback();
        return false;
    }
    if(!read_only && !merge_tag_rows(extra_tags))
    {
        rollback();
        return false;
    }

    if(sqlite3_prepare_v2(handle, "SELECT file_id, tag_id FROM file_tags;", -1, &st, nullptr) != SQLITE_OK)
    {
        fail();
        rollback();
        return false;
    }
    while((rc = sqlite3_step(st)) == SQLITE_ROW)
    {
        auto f = files.find(sqlite3_column_int64(st, 0));
        auto t = tags.find(sqlite3_column_int64(st, 1));
        if(f != files.end() && t != tags.end())
            f->second->add_tag(t->second);
    }
    sqlite3_finalize(st);
    if(rc != SQLITE_DONE)
    {
        fail();
        rollback();
        return false;
    }

    if(sqlite3_prepare_v2(handle, "SELECT tag_id, note, creator, year, url, taken, refused FROM tag_attr;", -1, &st,
        nullptr) != SQLITE_OK)
    {
        fail();
        rollback();
        return false;
    }
    while((rc = sqlite3_step(st)) == SQLITE_ROW)
    {
        auto t = tags.find(sqlite3_column_int64(st, 0));
        if(t == tags.end())
            continue;
        auto text = [&](int column) {
            const char *value = reinterpret_cast<const char*>(sqlite3_column_text(st, column));
            return value ? std::string(value, sqlite3_column_bytes(st, column)) : std::string();
        };
        tag_attrs a;
        a.note = text(1);
        a.creator = text(2);
        a.year = text(3);
        a.url = text(4);
        a.taken = text(5);
        a.refused = text(6);
        // Rows of tags merged at load (names differing in case) went with the extra tag; the survivor's stays.
        if(t->second->get_db_id() == sqlite3_column_int64(st, 0))
            t->second->set_attrs(a);
    }
    sqlite3_finalize(st);
    if(rc != SQLITE_DONE)
    {
        fail();
        rollback();
        return false;
    }

    if(sqlite3_prepare_v2(handle, "SELECT file_id, position, length, location, last_read FROM reading_progress;", -1,
        &st, nullptr) != SQLITE_OK)
    {
        fail();
        rollback();
        return false;
    }
    while((rc = sqlite3_step(st)) == SQLITE_ROW)
    {
        auto f = files.find(sqlite3_column_int64(st, 0));
        if(f == files.end())
            continue;
        reading_progress p;
        p.position = sqlite3_column_int64(st, 1);
        p.length = sqlite3_column_int64(st, 2);
        const char *location = reinterpret_cast<const char*>(sqlite3_column_text(st, 3));
        if(location)
            p.location.assign(location, sqlite3_column_bytes(st, 3));
        p.last_read = sqlite3_column_int64(st, 4);
        f->second->set_progress(p);
    }
    sqlite3_finalize(st);
    if(rc != SQLITE_DONE)
    {
        fail();
        rollback();
        return false;
    }

    // A row with no genre (NULL) was stored by a build that didn't read it: the song is read again. A catalog opened
    // read only may still lack the column.
    if(sqlite3_prepare_v2(handle, has_column("audio_tags", "genre")
        ? "SELECT file_id, title, artist, album, genre FROM audio_tags;"
        : "SELECT file_id, title, artist, album, NULL FROM audio_tags;", -1, &st, nullptr) != SQLITE_OK)
    {
        fail();
        rollback();
        return false;
    }
    while((rc = sqlite3_step(st)) == SQLITE_ROW)
    {
        auto f = files.find(sqlite3_column_int64(st, 0));
        if(f == files.end())
            continue;
        auto text = [&](int column) {
            const char *value = reinterpret_cast<const char*>(sqlite3_column_text(st, column));
            return value ? std::string(value, sqlite3_column_bytes(st, column)) : std::string();
        };
        audio_tags a;
        a.title = text(1);
        a.artist = text(2);
        a.album = text(3);
        a.genre = text(4);
        a.outdated = sqlite3_column_type(st, 4) == SQLITE_NULL;
        f->second->set_audio(a);
    }
    sqlite3_finalize(st);
    if(rc != SQLITE_DONE)
    {
        fail();
        rollback();
        return false;
    }

    // The library is still detached, so these only fill its memory.
    if(sqlite3_prepare_v2(handle, "SELECT id, name, query FROM board ORDER BY id;", -1, &st, nullptr) != SQLITE_OK)
    {
        fail();
        rollback();
        return false;
    }
    while((rc = sqlite3_step(st)) == SQLITE_ROW)
    {
        auto text = [&](int column) {
            const char *value = reinterpret_cast<const char*>(sqlite3_column_text(st, column));
            return value ? std::string(value, sqlite3_column_bytes(st, column)) : std::string();
        };
        lib.load_board(sqlite3_column_int64(st, 0), text(1), text(2));
    }
    sqlite3_finalize(st);
    if(rc != SQLITE_DONE)
    {
        fail();
        rollback();
        return false;
    }
    // A catalog opened read only may predate the frame (see add_board_frame).
    if(sqlite3_prepare_v2(handle, has_column("board_item", "frame")
        ? "SELECT board_id, file_id, x, y, scale, z, frame FROM board_item;"
        : "SELECT board_id, file_id, x, y, scale, z, -1 FROM board_item;", -1, &st, nullptr) != SQLITE_OK)
    {
        fail();
        rollback();
        return false;
    }
    while((rc = sqlite3_step(st)) == SQLITE_ROW)
    {
        board_item item;
        item.file_id = sqlite3_column_int64(st, 1);
        item.x = sqlite3_column_double(st, 2);
        item.y = sqlite3_column_double(st, 3);
        item.scale = sqlite3_column_double(st, 4);
        item.z = sqlite3_column_int(st, 5);
        item.frame = sqlite3_column_double(st, 6);
        // Items of a file that was merged away at load (drive-letter duplicates) are dropped with its row.
        if(files.count(item.file_id))
            lib.load_board_item(sqlite3_column_int64(st, 0), item);
    }
    sqlite3_finalize(st);
    if(rc != SQLITE_DONE)
    {
        fail();
        rollback();
        return false;
    }

    // A catalog opened read only may predate the marks and saved frames.
    if(has_column("file_mark", "time"))
    {
        if(sqlite3_prepare_v2(handle, "SELECT file_id, time, note FROM file_mark ORDER BY file_id, time;", -1, &st,
            nullptr) != SQLITE_OK)
        {
            fail();
            rollback();
            return false;
        }
        std::unordered_map<file*, std::vector<video_mark>> marks;
        while((rc = sqlite3_step(st)) == SQLITE_ROW)
        {
            auto f = files.find(sqlite3_column_int64(st, 0));
            if(f != files.end())
                marks[f->second].push_back(read_mark(st, 1));
        }
        sqlite3_finalize(st);
        if(rc != SQLITE_DONE)
        {
            fail();
            rollback();
            return false;
        }
        for(auto &m : marks)
            lib.set_marks(m.first, std::move(m.second));

        if(sqlite3_prepare_v2(handle, "SELECT file_id, video, time FROM frame_source;", -1, &st, nullptr) != SQLITE_OK)
        {
            fail();
            rollback();
            return false;
        }
        while((rc = sqlite3_step(st)) == SQLITE_ROW)
        {
            auto f = files.find(sqlite3_column_int64(st, 0));
            const char *video = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
            if(f == files.end() || !video)
                continue;
            frame_source source;
            source.video.assign(video, sqlite3_column_bytes(st, 1));
            source.time = sqlite3_column_double(st, 2);
            lib.set_frame_source(f->second, source);
        }
        sqlite3_finalize(st);
        if(rc != SQLITE_DONE)
        {
            fail();
            rollback();
            return false;
        }
    }

    if(sqlite3_prepare_v2(handle, "SELECT path FROM watched_folders;", -1, &st, nullptr) != SQLITE_OK)
    {
        fail();
        rollback();
        return false;
    }
    while((rc = sqlite3_step(st)) == SQLITE_ROW)
    {
        if(const char *folder = reinterpret_cast<const char*>(sqlite3_column_text(st, 0)))
            lib.watch_folder(std::string(folder, sqlite3_column_bytes(st, 0)));
    }
    sqlite3_finalize(st);
    if(rc != SQLITE_DONE)
    {
        fail();
        rollback();
        return false;
    }
    if(sqlite3_prepare_v2(handle, "SELECT path, identity FROM ignored_files;", -1, &st, nullptr) != SQLITE_OK)
    {
        fail();
        rollback();
        return false;
    }
    while((rc = sqlite3_step(st)) == SQLITE_ROW)
    {
        const char *path = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
        const char *identity = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
        if(path)
            lib.ignore_file(std::string(path, sqlite3_column_bytes(st, 0)),
                identity ? std::string(identity, sqlite3_column_bytes(st, 1)) : std::string());
    }
    sqlite3_finalize(st);
    if(rc != SQLITE_DONE)
    {
        fail();
        rollback();
        return false;
    }

    return commit();
}

bool database::has_content()
{
    if(!handle)
        return false;
    sqlite3_stmt* st = nullptr;
    bool any = false;
    if(sqlite3_prepare_v2(handle, "SELECT EXISTS(SELECT 1 FROM files) OR EXISTS(SELECT 1 FROM tags);", -1, &st, nullptr) == SQLITE_OK
        && sqlite3_step(st) == SQLITE_ROW)
        any = sqlite3_column_int(st, 0) != 0;
    sqlite3_finalize(st);
    return any;
}

bool database::backup_to(const std::filesystem::path &dest)
{
    if(!handle)
        return fail();
    std::error_code ec;
    std::filesystem::remove(dest, ec);
    sqlite3* out = nullptr;
    if(sqlite3_open_v2(dest.u8string().c_str(), &out, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK)
    {
        error = out ? sqlite3_errmsg(out) : "could not create the backup file";
        sqlite3_close(out);
        return false;
    }
    sqlite3_busy_timeout(out, 2000);
    bool ok = false;
    if(sqlite3_backup* copy = sqlite3_backup_init(out, "main", handle, "main"))
    {
        int rc = sqlite3_backup_step(copy, -1);
        sqlite3_backup_finish(copy);
        ok = rc == SQLITE_DONE;
    }
    if(ok)
    {
        // The copy inherits the source's WAL mode; a single file is easier to move and open.
        char *message = nullptr;
        ok = sqlite3_exec(out, "PRAGMA journal_mode = DELETE;", nullptr, nullptr, &message) == SQLITE_OK;
        sqlite3_free(message);
    }
    if(!ok)
        error = sqlite3_errmsg(out);
    sqlite3_close(out);
    if(!ok)
        std::filesystem::remove(dest, ec);
    return ok;
}

bool database::verify_file(const std::filesystem::path &file, std::string &error)
{
    sqlite3* h = nullptr;
    if(sqlite3_open_v2(file.u8string().c_str(), &h, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK)
    {
        error = h ? sqlite3_errmsg(h) : "could not open the file";
        sqlite3_close(h);
        return false;
    }
    bool ok = false;
    sqlite3_stmt* st = nullptr;
    if(sqlite3_prepare_v2(h, "PRAGMA quick_check;", -1, &st, nullptr) != SQLITE_OK || sqlite3_step(st) != SQLITE_ROW
        || std::string(reinterpret_cast<const char*>(sqlite3_column_text(st, 0))) != "ok")
        error = "the file is damaged or is not a database";
    else
    {
        sqlite3_finalize(st);
        st = nullptr;
        int v = 0;
        if(sqlite3_prepare_v2(h, "PRAGMA user_version;", -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
            v = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
        st = nullptr;
        bool tables = false;
        if(sqlite3_prepare_v2(h, "SELECT count(*) FROM sqlite_master WHERE name IN ('files','tags','file_tags');", -1, &st, nullptr) == SQLITE_OK
            && sqlite3_step(st) == SQLITE_ROW)
            tables = sqlite3_column_int(st, 0) == 3;
        if(!tables || v < 1)
            error = "the file is not a Corpus catalog";
        else if(v > schema_version)
            error = "the file was made by a newer version of Corpus";
        else
            ok = true;
    }
    sqlite3_finalize(st);
    sqlite3_close(h);
    return ok;
}

int database::file_version(const std::filesystem::path &file)
{
    std::error_code ec;
    if(!std::filesystem::exists(file, ec))
        return 0;
    sqlite3* h = nullptr;
    int v = 0;
    if(sqlite3_open_v2(file.u8string().c_str(), &h, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK)
    {
        sqlite3_busy_timeout(h, 2000);
        sqlite3_stmt* st = nullptr;
        if(sqlite3_prepare_v2(h, "PRAGMA user_version;", -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
            v = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
    }
    sqlite3_close(h);
    return v;
}

bool database::copy_file(const std::filesystem::path &source, const std::filesystem::path &dest, std::string &error)
{
    std::error_code ec;
    std::filesystem::remove(dest, ec);
    sqlite3* in = nullptr;
    sqlite3* out = nullptr;
    bool ok = false;
    if(sqlite3_open_v2(source.u8string().c_str(), &in, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK)
        error = in ? sqlite3_errmsg(in) : "could not open the catalog";
    else if(sqlite3_open_v2(dest.u8string().c_str(), &out, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK)
        error = out ? sqlite3_errmsg(out) : "could not create the backup file";
    else
    {
        sqlite3_busy_timeout(in, 2000);
        sqlite3_busy_timeout(out, 2000);
        if(sqlite3_backup* copy = sqlite3_backup_init(out, "main", in, "main"))
        {
            int rc = sqlite3_backup_step(copy, -1);
            sqlite3_backup_finish(copy);
            ok = rc == SQLITE_DONE;
        }
        if(ok)
            ok = sqlite3_exec(out, "PRAGMA journal_mode = DELETE;", nullptr, nullptr, nullptr) == SQLITE_OK;
        if(!ok)
            error = sqlite3_errmsg(out);
    }
    sqlite3_close(in);
    sqlite3_close(out);
    if(!ok)
        std::filesystem::remove(dest, ec);
    return ok;
}

const std::string& database::last_error() const
{
    return error;
}

void database::set_error(const std::string &message)
{
    error = message;
}

void database::clear_error()
{
    error.clear();
}

database::~database()
{
    close();
}
