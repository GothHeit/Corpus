cmake_minimum_required(VERSION 3.16)
project(Corpus VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Release unless asked otherwise: unoptimized, a search over many files runs several times slower and the .exe is bigger.
# Optimized for speed, stripped, with link-time optimization when the toolchain has it.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG")
set(CMAKE_EXE_LINKER_FLAGS_RELEASE "-s")
include(CheckIPOSupported)
check_ipo_supported(RESULT corpus_ipo_supported OUTPUT corpus_ipo_output LANGUAGES C CXX)
if(corpus_ipo_supported)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

# Warnings for our own C++ (not SQLite's C, not litehtml, which turns them off for itself). The GUI is left out until its
# few known warnings are fixed; add it to corpus_warnings then.
set(corpus_warnings "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wno-missing-field-initializers>")

add_library(corpus_core STATIC
    src/audio_depth.cpp
    src/audio_tags.cpp
    src/backup.cpp
    src/content_index.cpp
    src/epub_text.cpp
    src/database.cpp
    src/file.cpp
    src/file_identity.cpp
    src/folder_import.cpp
    src/library.cpp
    src/psd.cpp
    src/saving.cpp
    src/tag.cpp
    src/tag_export.cpp
    src/tag_query.cpp
    src/text.cpp
    src/update_logic.cpp
    src/video_marks.cpp
    src/zip_reader.cpp
    third_party/sqlite/sqlite3.c
)
target_include_directories(corpus_core PUBLIC include)
target_compile_options(corpus_core PRIVATE ${corpus_warnings})

# SQLite is always built optimized: unoptimized it runs several times slower.
set_source_files_properties(third_party/sqlite/sqlite3.c PROPERTIES
    COMPILE_DEFINITIONS "SQLITE_ENABLE_FTS5;SQLITE_DQS=0;SQLITE_OMIT_LOAD_EXTENSION;SQLITE_DEFAULT_FOREIGN_KEYS=1"
    COMPILE_OPTIONS "-O2"
)
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(corpus_core PUBLIC Threads::Threads)
endif()

# litehtml v0.10 (commit 9bc84b8, BSD) with its bundled gumbo HTML parser (Apache 2.0), for the EPUB reader.
# Vendored as is; their warnings are silenced here only, and like SQLite it is always built optimized.
file(GLOB litehtml_sources third_party/litehtml/src/*.cpp third_party/litehtml/src/gumbo/*.c)
add_library(litehtml STATIC ${litehtml_sources})
target_include_directories(litehtml PUBLIC third_party/litehtml/include
    PRIVATE third_party/litehtml/include/litehtml third_party/litehtml/src/gumbo/include
    third_party/litehtml/src/gumbo/include/gumbo)
target_compile_options(litehtml PRIVATE -w -O2)
set_target_properties(litehtml PROPERTIES C_STANDARD 99)

add_executable(corpus-cli apps/cli/main.cpp)
target_link_libraries(corpus-cli PRIVATE corpus_core)
target_compile_options(corpus-cli PRIVATE ${corpus_warnings})
if(WIN32)
    target_link_libraries(corpus-cli PRIVATE shell32)
endif()

# Storage round trip (and an optional load benchmark): corpus-roundtrip-test [work_dir] [file_count]
add_executable(corpus-roundtrip-test apps/cli/roundtrip_test.cpp)
target_link_libraries(corpus-roundtrip-test PRIVATE corpus_core)
target_compile_options(corpus-roundtrip-test PRIVATE ${corpus_warnings})

# Unit tests for tag queries, filtering, search, edits and removal: corpus-core-test [work_dir]
add_executable(corpus-core-test apps/cli/core_test.cpp)
target_link_libraries(corpus-core-test PRIVATE corpus_core)
target_compile_options(corpus-core-test PRIVATE ${corpus_warnings})

# PSD reader: tiny generated files, truncation and hostile headers: corpus-psd-test
add_executable(corpus-psd-test apps/cli/psd_test.cpp)
target_link_libraries(corpus-psd-test PRIVATE corpus_core)
target_compile_options(corpus-psd-test PRIVATE ${corpus_warnings})

# Audio bit depth reader: tiny generated headers: corpus-audio-depth-test
add_executable(corpus-audio-depth-test apps/cli/audio_depth_test.cpp)
target_link_libraries(corpus-audio-depth-test PRIVATE corpus_core)
target_compile_options(corpus-audio-depth-test PRIVATE ${corpus_warnings})

# Audio tag reader (ID3, Vorbis comments, MP4): tiny generated files, truncation, bit flips: corpus-audio-tags-test
add_executable(corpus-audio-tags-test apps/cli/audio_tags_test.cpp)
target_link_libraries(corpus-audio-tags-test PRIVATE corpus_core)
target_compile_options(corpus-audio-tags-test PRIVATE ${corpus_warnings})

# Text inside documents: zip reader and inflate, EPUB text, content index and indexer, search in text: corpus-content-test
add_executable(corpus-content-test apps/cli/content_test.cpp)
target_link_libraries(corpus-content-test PRIVATE corpus_core)
target_compile_options(corpus-content-test PRIVATE ${corpus_warnings})

# Update check: versions, release JSON, SHA256SUMS lines: corpus-update-test
add_executable(corpus-update-test apps/cli/update_test.cpp)
target_link_libraries(corpus-update-test PRIVATE corpus_core)
target_compile_options(corpus-update-test PRIVATE ${corpus_warnings})

# litehtml lays out a short HTML string with a stub container: corpus-litehtml-test
add_executable(corpus-litehtml-test apps/cli/litehtml_test.cpp)
target_link_libraries(corpus-litehtml-test PRIVATE litehtml)

if(WIN32)
    # Static runtime, like corpus-gui, so the tests run on Windows without the MinGW DLLs next to them.
    target_link_options(corpus-roundtrip-test PRIVATE -static-libgcc -static-libstdc++ -static)
    target_link_options(corpus-core-test PRIVATE -static-libgcc -static-libstdc++ -static)
    target_link_options(corpus-litehtml-test PRIVATE -static-libgcc -static-libstdc++ -static)
    target_link_options(corpus-content-test PRIVATE -static-libgcc -static-libstdc++ -static)
    target_link_options(corpus-update-test PRIVATE -static-libgcc -static-libstdc++ -static)
    target_link_options(corpus-psd-test PRIVATE -static-libgcc -static-libstdc++ -static)
    target_link_options(corpus-audio-depth-test PRIVATE -static-libgcc -static-libstdc++ -static)
    target_link_options(corpus-audio-tags-test PRIVATE -static-libgcc -static-libstdc++ -static)
endif()

if(WIN32)
    enable_language(RC)

    # The one place the version is written (project() above): apps/gui/version.hpp.in turns it into version.hpp for the
    # program's own text (strings.hpp), the update check and the version resource.
    configure_file(apps/gui/version.hpp.in "${CMAKE_BINARY_DIR}/generated/version.hpp" @ONLY)
    include_directories("${CMAKE_BINARY_DIR}/generated")

    # WIN32: a GUI program (-mwindows), so Windows doesn't open a console window next to it.
    add_executable(corpus-gui WIN32
        apps/gui/main.cpp
        apps/gui/window.cpp
        apps/gui/window_import.cpp
        apps/gui/window_changes.cpp
        apps/gui/window_sheets.cpp
        apps/gui/shortcuts_sheet.cpp
        apps/gui/window_files.cpp
        apps/gui/window_pages.cpp
        apps/gui/window_board.cpp
        apps/gui/window_results.cpp
        apps/gui/window_missing.cpp
        apps/gui/window_watch.cpp
        apps/gui/window_content.cpp
        apps/gui/window_audio.cpp
        apps/gui/audio_scan.cpp
        apps/gui/window_backup.cpp
        apps/gui/window_keys.cpp
        apps/gui/media_controls.cpp
        apps/gui/window_mouse.cpp
        apps/gui/title_bar.cpp
        apps/gui/text_field.cpp
        apps/gui/board_export.cpp
        apps/gui/board_frames.cpp
        apps/gui/board_view.cpp
        apps/gui/file_grid.cpp
        apps/gui/tag_panel.cpp
        apps/gui/tag_sidebar.cpp
        apps/gui/info_pane.cpp
        apps/gui/media_facts.cpp
        apps/gui/tooltip.cpp
        apps/gui/context_menu.cpp
        apps/gui/sheet.cpp
        apps/gui/rename_sheet.cpp
        apps/gui/tag_sheet.cpp
        apps/gui/tag_notes_sheet.cpp
        apps/gui/confirm_sheet.cpp
        apps/gui/folder_tags_sheet.cpp
        apps/gui/open_with.cpp
        apps/gui/single_instance.cpp
        apps/gui/filter_query.cpp
        apps/gui/import_bar.cpp
        apps/gui/missing_check.cpp
        apps/gui/moved_search.cpp
        apps/gui/folder_watch.cpp
        apps/gui/file_kind.cpp
        apps/gui/shell_files.cpp
        apps/gui/renderer.cpp
        apps/gui/thumbnails.cpp
        apps/gui/color_profile.cpp
        apps/gui/image_decoder.cpp
        apps/gui/book_pages.cpp
        apps/gui/pdf_book.cpp
        apps/gui/cbz_book.cpp
        apps/gui/epub_book.cpp
        apps/gui/text_book.cpp
        apps/gui/html_canvas.cpp
        apps/gui/inbox_capture.cpp
        apps/gui/zip_folder.cpp
        apps/gui/book_reader.cpp
        apps/gui/viewer.cpp
        apps/gui/viewer_image.cpp
        apps/gui/viewer_tiles.cpp
        apps/gui/viewer_book.cpp
        apps/gui/viewer_video.cpp
        apps/gui/viewer_audio.cpp
        apps/gui/viewer_stage.cpp
        apps/gui/viewer_overlays.cpp
        apps/gui/viewer_input.cpp
        apps/gui/settings_page.cpp
        apps/gui/updater.cpp
        apps/gui/update_verify.cpp
        apps/gui/window_update.cpp
        apps/gui/licenses.cpp
        apps/gui/video_player.cpp
        apps/gui/ui_util.cpp
        apps/gui/resource.rc
    )
    set_target_properties(corpus-gui PROPERTIES OUTPUT_NAME Corpus)
    target_compile_definitions(corpus-gui PRIVATE UNICODE _UNICODE)
    # libmpv's header only: the DLL is loaded at run time, the first time a video opens (see video_player.cpp).
    target_include_directories(corpus-gui PRIVATE third_party/mpv)
    target_link_libraries(corpus-gui PRIVATE corpus_core litehtml d2d1 dwrite dwmapi gdi32 user32 advapi32 shell32 ole32 windowscodecs propsys uuid
        runtimeobject shcore shlwapi winhttp bcrypt)
    target_link_options(corpus-gui PRIVATE -static-libgcc -static-libstdc++ -static)

    # Tiled decoding of pictures too big for one bitmap, on a 30000x20000 picture drawn by the test: corpus-tile-test
    add_executable(corpus-tile-test apps/gui/tile_test.cpp apps/gui/image_decoder.cpp apps/gui/color_profile.cpp
        apps/gui/ui_util.cpp)
    target_compile_definitions(corpus-tile-test PRIVATE UNICODE _UNICODE)
    target_link_libraries(corpus-tile-test PRIVATE corpus_core d2d1 dwrite dwmapi gdi32 user32 advapi32 shell32 ole32 windowscodecs
        uuid shcore shlwapi)
    target_link_options(corpus-tile-test PRIVATE -municode -static-libgcc -static-libstdc++ -static)

    # The board's PNG export, on pictures drawn by the test: corpus-board-export-test
    add_executable(corpus-board-export-test apps/gui/board_export_test.cpp apps/gui/board_export.cpp apps/gui/image_decoder.cpp
        apps/gui/color_profile.cpp apps/gui/ui_util.cpp)
    target_compile_definitions(corpus-board-export-test PRIVATE UNICODE _UNICODE)
    target_link_libraries(corpus-board-export-test PRIVATE corpus_core d2d1 dwrite dwmapi gdi32 user32 advapi32 shell32 ole32
        windowscodecs uuid shcore shlwapi)
    target_link_options(corpus-board-export-test PRIVATE -municode -static-libgcc -static-libstdc++ -static)

    # The updater's SHA-256 and signature checks on known values: corpus-update-verify-test
    add_executable(corpus-update-verify-test apps/gui/update_verify_test.cpp apps/gui/update_verify.cpp)
    target_compile_definitions(corpus-update-verify-test PRIVATE UNICODE _UNICODE)
    target_link_libraries(corpus-update-verify-test PRIVATE bcrypt)
    target_link_options(corpus-update-verify-test PRIVATE -municode -static-libgcc -static-libstdc++ -static)

    # libmpv-2.dll goes inside Corpus.exe when it is there at configure time (tools/get-libmpv.ps1 puts it in
    # build-gui), so Corpus is a single .exe; video_player.cpp writes it out the first time a video opens. It goes in
    # compressed by tools/pack-libmpv.py (a third of the .exe's size otherwise), and is unpacked with the Windows
    # Compression API. Its hash names the copy written out, so a build with another DLL writes its own. Without it
    # (or without Python) the build still works, and videos play only with a libmpv-2.dll next to the .exe.
    set(CORPUS_LIBMPV_DLL "${CMAKE_BINARY_DIR}/libmpv-2.dll" CACHE FILEPATH "libmpv-2.dll to build into Corpus.exe")
    find_package(Python3 COMPONENTS Interpreter)
    if(EXISTS "${CORPUS_LIBMPV_DLL}" AND Python3_FOUND)
        file(SHA256 "${CORPUS_LIBMPV_DLL}" libmpv_hash)
        string(SUBSTRING "${libmpv_hash}" 0 16 libmpv_tag)
        set(libmpv_packed "${CMAKE_BINARY_DIR}/libmpv.pack")
        add_custom_command(OUTPUT "${libmpv_packed}"
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/pack-libmpv.py" "${CORPUS_LIBMPV_DLL}" "${libmpv_packed}"
            DEPENDS "${CORPUS_LIBMPV_DLL}" "${CMAKE_SOURCE_DIR}/tools/pack-libmpv.py"
            COMMENT "Compressing libmpv-2.dll"
            VERBATIM)
        add_custom_target(libmpv_pack DEPENDS "${libmpv_packed}")
        add_dependencies(corpus-gui libmpv_pack)
        set(libmpv_rc "${CMAKE_BINARY_DIR}/libmpv.rc")
        file(WRITE "${libmpv_rc}"
            "#include \"${CMAKE_SOURCE_DIR}/apps/gui/resource.h\"\n"
            "IDR_LIBMPV RCDATA \"${libmpv_packed}\"\n")
        set_source_files_properties("${libmpv_rc}" PROPERTIES OBJECT_DEPENDS "${libmpv_packed}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CORPUS_LIBMPV_DLL}")
        target_sources(corpus-gui PRIVATE "${libmpv_rc}")
        set_source_files_properties(apps/gui/video_player.cpp PROPERTIES COMPILE_DEFINITIONS "CORPUS_LIBMPV_TAG=\"${libmpv_tag}\"")
        message(STATUS "libmpv: building ${CORPUS_LIBMPV_DLL} into Corpus.exe")
    elseif(EXISTS "${CORPUS_LIBMPV_DLL}")
        message(WARNING "libmpv: Python 3 not found, so ${CORPUS_LIBMPV_DLL} can't be compressed into Corpus.exe, which will play videos only with the DLL next to it")
    else()
        message(STATUS "libmpv: ${CORPUS_LIBMPV_DLL} not found, Corpus.exe plays videos only with it next to it")
    endif()
endif()
