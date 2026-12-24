// Unit tests for the core model: tag queries, search, edits and removal, moved files, reading progress,
// folder import.
//
// Usage: corpus-core-test [work_dir]
// work_dir holds the databases and files used by the write-through and moved file tests (default: the temp folder).

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#ifdef __linux__
#include <sys/mount.h>
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "../../include/backup.hpp"
#include "../../include/database.hpp"
#include "../../include/file.hpp"
#include "../../include/file_identity.hpp"
#include "../../include/folder_import.hpp"
#include "../../include/library.hpp"
#include "../../include/saving.hpp"
#include "../../include/tag.hpp"
#include "../../include/tag_export.hpp"
#include "../../include/tag_query.hpp"
#include "../../include/text.hpp"
#include "../../third_party/sqlite/sqlite3.h"

static int failures = 0;

static void check(bool ok, const std::string &what)
{
    if(!ok)
    {
        std::cout << "FAIL: " << what << '\n';
        failures++;
    }
}

static std::set<std::string> paths(const std::vector<file*> &files)
{
    std::set<std::string> out;
    for(const file* f : files)
    {
        out.insert(f->get_path());
    }
    return out;
}

static std::set<std::string> tag_names(const file* f)
{
    std::set<std::string> out;
    for(const tag* t : f->get_tags())
    {
        out.insert(t->get_id());
    }
    return out;
}

static bool contains(const std::vector<file*> &files, const file* f)
{
    for(const file* x : files)
    {
        if(x == f)
            return true;
    }
    return false;
}

// Parses the query and evaluates it against a file with the given tags.
static bool matches(const std::string &query, std::initializer_list<const char*> names, const std::string &path = "")
{
    std::vector<tag> storage;
    storage.reserve(names.size());
    std::vector<tag*> tags;
    for(const char* n : names)
    {
        storage.emplace_back(n);
        tags.push_back(&storage.back());
    }
    std::unique_ptr<QueryNode> ast = ParseQuery(query);
    if(!ast)
    {
        std::cout << "FAIL: \"" << query << "\" should parse\n";
        failures++;
        return false;
    }
    return ast->Evaluate(tags, fold_search(path));
}

static void tag_query_parsing()
{
    check(matches("cat", {"cat"}), "single tag matches");
    check(!matches("cat", {"dog"}), "single tag doesn't match another");
    check(!matches("cat", {}), "single tag doesn't match an untagged file");
    check(matches("CAT", {"Cat"}), "tag names match ignoring case");

    check(matches("cat AND dog", {"cat", "dog"}), "AND with both tags");
    check(!matches("cat AND dog", {"cat"}), "AND with one tag");
    check(matches("cat dog", {"dog", "cat"}), "juxtaposition means AND");
    check(!matches("cat dog", {"dog"}), "juxtaposition needs both tags");

    check(matches("cat OR dog", {"dog"}), "OR with one tag");
    check(!matches("cat OR dog", {"bird"}), "OR with neither tag");

    check(matches("NOT cat", {"dog"}), "NOT without the tag");
    check(!matches("NOT cat", {"cat"}), "NOT with the tag");
    check(matches("-cat", {}), "minus negates");
    check(!matches("dog -cat", {"dog", "cat"}), "minus inside a term");
    check(matches("dog -cat", {"dog"}), "minus inside a term, tag absent");
    check(matches("NOT NOT cat", {"cat"}), "double NOT");
    check(matches("--cat", {"cat"}), "double minus");
    check(matches("sci-fi", {"sci-fi"}), "a hyphen inside a word is part of the tag");
    check(!matches("sci-fi", {"sci"}), "a hyphenated tag isn't split at the hyphen");
    check(matches("-sci-fi", {"sci"}), "leading minus negates a hyphenated tag");
    check(!matches("-sci-fi", {"sci-fi"}), "leading minus negates a hyphenated tag, tag present");
    check(matches("dog -sci-fi", {"dog"}), "minus before a hyphenated tag inside a term");
    check(matches("(dog)-cat", {"dog"}), "minus right after a parenthesis negates");
    check(matches("cat-", {"cat-"}), "a trailing hyphen is part of the tag");

    // AND binds tighter than OR.
    check(matches("cat OR dog bird", {"cat"}), "a OR b c is a OR (b AND c), left side");
    check(!matches("cat OR dog bird", {"dog"}), "a OR b c is a OR (b AND c), right side partial");
    check(matches("cat dog OR bird", {"bird"}), "a b OR c is (a AND b) OR c");
    check(!matches("(cat OR dog) bird", {"cat"}), "parentheses group OR first");
    check(matches("(cat OR dog) bird", {"dog", "bird"}), "parentheses group OR first, match");
    check(matches("-(cat OR dog)", {"bird"}), "minus negates a group");
    check(!matches("-(cat OR dog)", {"dog"}), "minus negates a group, tag present");
    check(matches("((cat))", {"cat"}), "nested parentheses");
    check(matches("(cat)(dog)", {"cat", "dog"}), "groups without spaces are ANDed");
    check(matches("  cat   OR   dog  ", {"dog"}), "extra spaces are ignored");

    // Operators are uppercase only; anything else is a tag name.
    check(matches("cat and dog", {"cat", "and", "dog"}), "lowercase 'and' is a tag");
    check(!matches("cat and dog", {"cat", "dog"}), "lowercase 'and' is a required tag");
}

static void tag_query_files()
{
    check(matches("ext:psd", {}, "a/x.psd"), "ext matches the extension");
    check(matches("EXT:.PSD", {}, "a/x.psd"), "ext ignores case and a leading dot");
    check(!matches("ext:psd", {}, "a/x.psd.bak"), "ext is the last extension");
    check(!matches("ext:y", {}, "d.y/file"), "a dot in a folder is no extension");
    check(matches("ext:psd | ext:png", {}, "b.png"), "| is OR");
    check(matches("cat|dog", {"dog"}), "| needs no spaces");
    check(!matches("inbox:", {"misc"}), "inbox: by default holds untagged files only");
    check(matches("inbox:", {}), "inbox: for an untagged file");
    set_inbox_roots({"Maison", "ref"});
    check(inbox_roots().size() == 2 && inbox_roots()[0] == "maison", "inbox roots are kept folded");
    check(matches("inbox:", {"misc"}), "inbox: without maison or ref tags");
    check(!matches("inbox:", {"Maison/Piece/01"}), "inbox: leaves out maison/*");
    check(!matches("inbox:", {"ref/x", "misc"}), "inbox: leaves out ref/*");
    check(matches("-inbox:", {"ref/x"}), "NOT inbox:");
    check(matches("\"blood luster\"", {}, "a/blood luster.jpg"), "phrase in the path");
    check(matches("\"blood luster\"", {"ref/blood_luster"}), "phrase in a tag name, _ is a space");
    check(matches("\"CAFE noir\"", {}, "caf\xC3\xA9 noir.png"), "phrase ignores case and accents");
    check(!matches("\"blood luster\"", {"blood", "luster"}), "phrase needs the words together");
    check(matches("-\"blood\" cat", {"cat"}), "NOT phrase");
    check(ParseQuery("\"abc") == nullptr, "unterminated phrase is rejected");
    check(ParseQuery("\"\"") == nullptr, "empty phrase is rejected");
    check(ParseQuery("ext:") == nullptr, "ext: needs an extension");
    check(ParseQuery("a |") == nullptr, "dangling | is rejected");

    // Outside braces, with the library search.
    library lib;
    lib.add_file("p/a.psd");
    lib.add_file("p/b.jpg");
    file *c = lib.add_file("p/Blood Luster.psd");
    lib.edit_file(c, lib.retrieve_tag("ref/x"), 1);
    check(paths(lib.search("ext:psd").files) == std::set<std::string>{"p/a.psd", "p/Blood Luster.psd"}, "ext: needs no braces");
    check(paths(lib.search("ext:psd inbox:").files) == std::set<std::string>{"p/a.psd"}, "file terms combine");
    check(paths(lib.search("\"blood luster\" ext:psd").files) == std::set<std::string>{"p/Blood Luster.psd"}, "phrase needs no braces");
    check(paths(lib.search("-ext:psd").files) == std::set<std::string>{"p/b.jpg"}, "-ext: negates");
    check(paths(lib.search("a ext:psd {ref/x}").files).empty(), "plain words, file terms and groups together");
    check(lib.search("ext:").error == SearchError::BadExpression, "a bad file term is an error");
    check(lib.search("\"abc").valid(), "a lone quote outside braces is a plain character");
    check(lib.search("{\"abc}").error != SearchError::None, "an open quote inside braces is an error");
    set_inbox_roots({});
}

static void tag_query_malformed()
{
    const char* bad[] = {
        "", "   ", "(", ")", "()", "-", "NOT", "AND", "OR",
        "cat AND", "AND cat", "cat OR", "OR cat", "cat OR OR dog", "cat AND AND dog",
        "(cat", "cat)", "((cat)", "(cat))", "cat (dog", "cat -", "cat NOT", "cat OR ()",
    };
    for(const char* q : bad)
    {
        check(ParseQuery(q) == nullptr, std::string("\"") + q + "\" is rejected");
    }
}

// Files: a.jpg {image, cat}, b.png {image, dog}, c.txt {document}, d.bin {}.
static void fill(library &lib)
{
    lib.edit_file(lib.add_file("photos/a.jpg"), lib.retrieve_tag("image"), 1);
    lib.edit_file(lib.add_file("photos/a.jpg"), lib.retrieve_tag("cat"), 1);
    lib.edit_file(lib.add_file("photos/b.png"), lib.retrieve_tag("image"), 1);
    lib.edit_file(lib.add_file("photos/b.png"), lib.retrieve_tag("dog"), 1);
    lib.edit_file(lib.add_file("docs/c.txt"), lib.retrieve_tag("document"), 1);
    lib.add_file("d.bin");
}

static void searching()
{
    library lib;
    fill(lib);

    SearchResult r = lib.search("");
    check(r.valid() && r.files.size() == 4, "empty search returns every visible file");

    r = lib.search("PHOTOS");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/a.jpg", "photos/b.png"}, "text search on paths ignores case");
    r = lib.search("docu");
    check(r.valid() && paths(r.files) == std::set<std::string>{"docs/c.txt"}, "text search matches part of a tag");
    r = lib.search("zzz");
    check(r.valid() && r.files.empty(), "text search with no match is valid and empty");

    r = lib.search("{image -cat}");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/b.png"}, "tag expression search");
    r = lib.search("{NOT image}");
    check(r.valid() && paths(r.files) == std::set<std::string>{"docs/c.txt", "d.bin"}, "negated tag expression search");
    r = lib.search("{dog OR document}");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/b.png", "docs/c.txt"}, "OR tag expression search");
    r = lib.search("{nosuchtag}");
    check(r.valid() && r.files.empty(), "unknown tag is a valid, empty search");
    r = lib.search("a.jpg{image}");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/a.jpg"}, "text and tag expression together");
    r = lib.search("a.jpg {image}");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/a.jpg"}, "spaces before the braces are ignored");
    r = lib.search("  {image}  photos ");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/a.jpg", "photos/b.png"}, "spaces after the braces are ignored");
    r = lib.search("   {document}");
    check(r.valid() && paths(r.files) == std::set<std::string>{"docs/c.txt"}, "only spaces besides the braces means no text");

    r = lib.search(" photos  ");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/a.jpg", "photos/b.png"}, "spaces around a text search are ignored");
    r = lib.search("   ");
    check(r.valid() && r.files.size() == 4, "a search of only spaces returns every visible file");
    r = lib.search("{image}{cat}");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/a.jpg"}, "every group must match");
    r = lib.search("{image} photos {-dog}");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/a.jpg"}, "groups and text are combined");
    r = lib.search("{cat OR dog} {document}");
    check(r.valid() && r.files.empty(), "groups that never match together give nothing");

    check(!lib.search("{image").valid(), "unclosed brace is invalid");
    check(!lib.search("{image} {cat").valid(), "an unclosed second group is invalid");
    check(!lib.search("{image} {}").valid(), "an empty second group is invalid");
    check(!lib.search("{image} {cat OR}").valid(), "a malformed second group is invalid");
    check(!lib.search("{image {cat}").valid(), "a brace opened inside a group is invalid");
    check(!lib.search("{}").valid(), "empty braces are invalid");
    check(!lib.search("{image AND}").valid(), "malformed expression in braces is invalid");
    check(!lib.search("{(image}").valid(), "unbalanced parenthesis in braces is invalid");
    check(lib.search("image}").valid(), "a closing brace alone is plain text");
    check(lib.search("{image}").error == SearchError::None, "a valid search has no error");
    check(lib.search("{image").error == SearchError::UnclosedBrace, "unclosed brace is reported as such");
    check(lib.search("{image {cat}").error == SearchError::UnclosedBrace, "a brace opened inside a group is an unclosed brace");
    check(lib.search("{}").error == SearchError::BadExpression, "empty braces are a bad expression");
    check(lib.search("{image AND}").error == SearchError::BadExpression, "an incomplete expression is a bad expression");
    check(lib.search("{a AND} {b").error == SearchError::BadExpression, "the first problem from the left is reported");
    check(lib.search("{a} {b").error == SearchError::UnclosedBrace, "an unclosed group after a valid one is an unclosed brace");

    lib.edit_file(lib.find_file("d.bin"), lib.retrieve_tag("sci-fi"), 1);
    r = lib.search("{sci-fi}");
    check(r.valid() && paths(r.files) == std::set<std::string>{"d.bin"}, "search for a hyphenated tag");
    r = lib.search("{-sci-fi -image}");
    check(r.valid() && paths(r.files) == std::set<std::string>{"docs/c.txt"}, "search excluding a hyphenated tag");

    {
        library spaced;
        spaced.edit_file(spaced.add_file("my photos/e.jpg"), spaced.retrieve_tag("image"), 1);
        r = spaced.search("my  {image}  photos");
        check(r.valid() && r.files.size() == 1, "words around braces each match");
        r = spaced.search("my{image}photos");
        check(r.valid() && r.files.size() == 1, "words touching the braces each match");
        r = spaced.search("my {-image} photos");
        check(r.valid() && r.files.empty(), "words still need the group to match");
    }

    // Words match separately, in any order, each in the path or a tag name.
    r = lib.search("jpg photos");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/a.jpg"}, "every word must match");
    r = lib.search("photos jpg");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/a.jpg"}, "words match in any order");
    r = lib.search("a.jpg cat");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/a.jpg"}, "one word in the path, one in a tag");
    r = lib.search("dog cat");
    check(r.valid() && r.files.empty(), "two words in tags of different files find nothing");
    r = lib.search("ima ima  IMAGE");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/a.jpg", "photos/b.png"}, "repeated words are one");
    r = lib.search("photos/a");
    check(r.valid() && paths(r.files) == std::set<std::string>{"photos/a.jpg"}, "a word can span path separators");
}

// Case-insensitive matching folds letters beyond ASCII too, without dropping accents.
static void case_folding()
{
    check(fold_case("Ação ÉTÉ Ñandú") == "ação été ñandú", "fold_case lowers accented Latin letters");
    check(fold_case("ŁÓDŹ Ǆ ẞ İ") == "łódź ǆ ß i", "fold_case lowers Latin Extended letters");
    check(fold_case("ΣΟΦΊΑ σοφίας") == "σοφία σοφίασ", "fold_case lowers Greek, final sigma included");
    check(fold_case("МОСКВА Ёж") == "москва ёж", "fold_case lowers Cyrillic");
    check(fold_case("ＡＢＣ") == "ａｂｃ", "fold_case lowers fullwidth letters");
    check(fold_case("ƠN ƯỚC Ǵ Ə Ɓ Ȣ") == "ơn ước ǵ ə ɓ ȣ", "fold_case lowers irregular Latin Extended-B letters");
    check(fold_case("ἈΘῆΝΑΙ ᾈ Ῥ Ὼ") == "ἀθῆναι ᾀ ῥ ὼ", "fold_case lowers polytonic Greek");
    check(fold_case("ᲡᲐᲥᲐᲠᲗᲕᲔᲚᲝ Ⴀ ᎠᏍ Ⅻ Ⓐ 𐐀") == "საქართველო ⴀ ꭰꮝ ⅻ ⓐ 𐐨", "fold_case lowers other scripts");
    check(fold_case("日本 ✓ 😀") == "日本 ✓ 😀", "fold_case keeps other characters");
    check(fold_case("A\xff\xc3" "B\xc3") == "a\xff\xc3" "b\xc3", "fold_case keeps bytes that aren't UTF-8");
    check(fold_case("ação") != fold_case("acao"), "fold_case keeps accents");

    check(fold_search("Ação ÉTÉ Ñandú") == "acao ete nandu", "fold_search drops Latin accents");
    check(fold_search("ŁÓDŹ Øre đ İ Straße") == "lodz ore d i strasse", "fold_search plain letters for strokes, ß as ss");
    check(fold_search("Tiếng Việt ƠN") == "tieng viet on", "fold_search drops Vietnamese accents");
    check(fold_search("ΣΟΦΊΑ ἈΘῆΝΑΙ") == "σοφια αθηναι", "fold_search drops Greek accents");
    check(fold_search("Ёж") == "еж", "fold_search drops Cyrillic accents");
    check(fold_search("Ǿǿ") == "oo", "fold_search turns ǿ into a plain o");
    check(fold_search("с\xd2\x83вѧтъ") == "свѧтъ", "fold_search drops Cyrillic combining marks (titlo)");
    check(fold_search("Ac\xcc\xa7" "a\xcc\x83" "o") == "acao", "fold_search drops combining marks (decomposed text)");
    check(fold_search("日本 ✓ 😀 ＡＢＣ") == "日本 ✓ 😀 ａｂｃ", "fold_search keeps other characters");
    check(fold_search("A\xff\xc3") == "a\xff\xc3", "fold_search keeps bytes that aren't UTF-8");

    check(matches("ação", {"Ação"}) && matches("AÇÃO", {"ação"}), "tag queries ignore case beyond ASCII");
    check(!matches("acao", {"Ação"}), "tag queries don't ignore accents");
    check(matches("ơn", {"Ơn"}) && matches("ἀθῆναι", {"ἈΘῆΝΑΙ"}), "tag queries ignore Vietnamese and polytonic case");

    library lib;
    lib.edit_file(lib.add_file("fotos/Verão.jpg"), lib.retrieve_tag("Ação"), 1);
    lib.add_file("docs/МОСКВА.txt");
    SearchResult r = lib.search("{ação}");
    check(r.valid() && paths(r.files) == std::set<std::string>{"fotos/Verão.jpg"}, "tag search ignores case beyond ASCII");
    r = lib.search("VERÃO");
    check(r.valid() && paths(r.files) == std::set<std::string>{"fotos/Verão.jpg"}, "text search ignores accented case");
    r = lib.search("AÇÃ");
    check(r.valid() && paths(r.files) == std::set<std::string>{"fotos/Verão.jpg"}, "text search on tags ignores accented case");
    r = lib.search("москва");
    check(r.valid() && paths(r.files) == std::set<std::string>{"docs/МОСКВА.txt"}, "text search ignores Cyrillic case");
    r = lib.search("verao");
    check(r.valid() && paths(r.files) == std::set<std::string>{"fotos/Verão.jpg"}, "text search ignores accents");
    r = lib.search("ACAO");
    check(r.valid() && paths(r.files) == std::set<std::string>{"fotos/Verão.jpg"}, "text search on tags ignores accents");
    r = lib.search("{acao}");
    check(r.valid() && r.files.empty(), "a tag group names one tag: accents count there");

    lib.rename_tag(lib.find_tag("Ação"), "Ơn");
    r = lib.search("{ơn}");
    check(r.valid() && paths(r.files) == std::set<std::string>{"fotos/Verão.jpg"}, "tag search sees a renamed tag");
    r = lib.search("ƠN");
    check(r.valid() && paths(r.files) == std::set<std::string>{"fotos/Verão.jpg"}, "text search sees a renamed tag");
    r = lib.search("{ação}");
    check(r.valid() && r.files.empty(), "tag search forgets a tag's old name");
}

static void edits()
{
    library lib;
    file* f = lib.add_file("a.jpg");
    check(lib.add_file("a.jpg") == f, "adding a path twice returns the same file");
    check(lib.get_files().size() == 1, "adding a path twice keeps one file");
    check(lib.find_file("a.jpg") == f, "find_file finds an added file");
    check(lib.find_file("b.jpg") == nullptr, "find_file doesn't find a missing file");
#ifdef _WIN32
    file* upper = lib.add_file("C:\\photos\\a.jpg");
    check(lib.add_file("c:\\photos\\a.jpg") == upper && lib.find_file("c:\\photos\\a.jpg") == upper,
        "a lower case drive letter is the same drive");
    check(lib.add_files({{"c:\\photos\\a.jpg", ""}}) == 0, "add_files sees a lower case drive letter as the same drive");
    check(lib.remove_file(upper), "remove a file with a drive letter");
#endif
    check(lib.get_files().size() == 1, "find_file doesn't add files");

    tag* t = lib.create_tag("image");
    check(lib.create_tag("image") == t, "creating a tag twice returns the same tag");
    check(lib.retrieve_tag("image") == t, "retrieve_tag returns an existing tag");
    check(lib.find_tag("IMAGE") == t && lib.create_tag("Image") == t && lib.retrieve_tag("iMaGe") == t,
        "tag lookup and creation ignore case");
    check(lib.get_tags().size() == 1 && t->get_id() == "image", "one tag, first spelling kept");
    check(lib.find_tag("imagé") == nullptr, "tag lookup keeps accents");

    lib.edit_file(f, t, 1);
    lib.edit_file(f, t, 1);
    check(f->get_tags().size() == 1 && t->get_files().size() == 1, "tagging twice links once");
    check(f->tagged(t) && contains(t->get_files(), f), "tagging links both ways");

    tag* other = lib.create_tag("other");
    lib.edit_file(f, other, 0);
    check(f->get_tags().size() == 1, "untagging a tag the file doesn't have does nothing");
    lib.edit_file(f, t, 0);
    check(!f->tagged(t) && t->get_files().empty(), "untagging unlinks both ways");

    lib.edit_file(f, t, 1);
    check(lib.rename_tag(t, "picture") == rename_result::Renamed, "rename to a free name");
    check(t->get_id() == "picture", "rename changes the tag name");
    check(lib.find_tag("picture") == t && lib.find_tag("image") == nullptr, "rename updates lookup");
    check(f->tagged(t), "rename keeps the tag's files");
    check(lib.rename_tag(t, "Picture") == rename_result::Renamed && lib.find_tag("picture") == t &&
        t->get_id() == "Picture", "rename changing only case");
    check(lib.retrieve_tag("image") != t, "the old name is free for a new tag");
    check(!lib.edit_file(nullptr, t, 1) && !lib.edit_file(f, nullptr, 1), "edit_file refuses nullptr");
    check(lib.edit_file(f, t, 1), "edit_file is true when the file already is as asked");

    // Linking from the tag side updates both sides, like tag::remove_file.
    tag loose("loose");
    file h("h.jpg");
    loose.add_file(&h);
    loose.add_file(&h);
    check(h.tagged(&loose) && h.get_tags().size() == 1, "tag::add_file links the file back once");
    check(loose.get_files().size() == 1, "tag::add_file adds a file once");
    loose.remove_file(&h);
    check(!h.tagged(&loose) && loose.get_files().empty(), "tag::remove_file unlinks both sides");
}

static void removal()
{
    library lib;
    fill(lib);
    file* a = lib.find_file("photos/a.jpg");
    tag* image = lib.find_tag("image");
    tag* cat = lib.find_tag("cat");

    check(lib.remove_file(a), "remove a file");
    check(lib.find_file("photos/a.jpg") == nullptr, "removed file can't be found");
    check(lib.get_files().size() == 3, "removed file leaves the file list");
    check(paths(lib.search("").files).count("photos/a.jpg") == 0, "removed file leaves searches");
    check(paths(image->get_files()) == std::set<std::string>{"photos/b.png"}, "removed file leaves its tags");
    check(cat->get_files().empty(), "a tag can be left with no files");
    check(lib.find_tag("cat") == cat, "removing a file keeps its tags");
    check(!lib.remove_file(nullptr), "removing nullptr fails");

    file* b = lib.find_file("photos/b.png");
    library other;
    file* foreign = other.add_file("photos/b.png");
    check(!lib.remove_file(foreign), "removing another library's file with the same path fails");
    check(lib.find_file("photos/b.png") == b && other.find_file("photos/b.png") == foreign, "failed removal changes nothing");

    check(lib.remove_file(b), "remove a tagged file");
    check(lib.search("{image}").files.empty(), "a tag search loses the removed file");
    check(lib.add_file("photos/a.jpg") != nullptr && lib.find_file("photos/a.jpg")->get_tags().empty(), "re-adding a removed path makes a new untagged file");

    // Tags
    library tl;
    fill(tl);
    image = tl.find_tag("image");
    tag* dog = tl.find_tag("dog");
    file* pb = tl.find_file("photos/b.png");
    check(tl.delete_tag(dog), "delete a tag");
    check(tl.find_tag("dog") == nullptr && tl.get_tags().size() == 3, "deleted tag leaves the tag list");
    check(tag_names(pb) == std::set<std::string>{"image"}, "deleted tag leaves its files");
    check(tl.get_files().size() == 4, "deleting a tag keeps its files");

    check(tl.delete_tag(image), "delete another tag");
    check(tl.search("{image}").files.empty() && tl.find_tag("image") == nullptr, "a deleted tag matches nothing");

    check(!tl.delete_tag(nullptr), "deleting nullptr fails");
    library ol;
    tag* foreign_tag = ol.create_tag("cat");
    check(!tl.delete_tag(foreign_tag), "deleting another library's tag with the same name fails");
    check(tl.find_tag("cat") != nullptr && ol.find_tag("cat") == foreign_tag, "failed delete changes nothing");
    check(tl.retrieve_tag("dog") != nullptr && tl.find_tag("dog")->get_files().empty(), "re-creating a deleted tag makes a new empty tag");
}

static void remove_db(const std::filesystem::path &path)
{
    std::filesystem::remove(path);
    std::filesystem::remove(path.string() + "-wal");
    std::filesystem::remove(path.string() + "-shm");
}

// remove_file and delete_tag with a database attached: the rows (and their links) go, and a failed
// delete leaves memory untouched.
static void removal_write_through(const std::filesystem::path &dir)
{
    const std::filesystem::path db_path = dir / "core_test.db";
    remove_db(db_path);

    {
        database db;
        bool ok = db.open(db_path);
        check(ok, "open database: " + db.last_error());
        library lib;
        ok = open_library(lib, db);
        check(ok, "set up an empty database: " + db.last_error());
        fill(lib);
        check(lib.remove_file(lib.find_file("photos/a.jpg")), "remove a file with a database");
        check(lib.delete_tag(lib.find_tag("dog")), "delete a tag with a database");
        check(db.last_error().empty(), "removals write without errors: " + db.last_error());
    }
    {
        database db;
        bool ok = db.open(db_path);
        check(ok, "reopen database: " + db.last_error());
        library lib;
        ok = open_library(lib, db);
        check(ok, "load database: " + db.last_error());
        check(paths(lib.get_files()) == std::set<std::string>{"photos/b.png", "docs/c.txt", "d.bin"}, "removed file stays removed");
        check(lib.find_tag("dog") == nullptr, "deleted tag stays deleted");
        check(lib.find_tag("cat") && lib.find_tag("cat")->get_files().empty(), "removed file's links are gone");
        check(tag_names(lib.find_file("photos/b.png")) == std::set<std::string>{"image"}, "deleted tag's links are gone");

        // A closed database makes every delete fail.
        db.close();
        file* b = lib.find_file("photos/b.png");
        tag* image = lib.find_tag("image");
        check(!lib.remove_file(b), "remove_file fails when the database does");
        check(lib.find_file("photos/b.png") == b && b->tagged(image), "failed remove_file leaves the file");
        check(!lib.delete_tag(image), "delete_tag fails when the database does");
        check(lib.find_tag("image") == image && b->tagged(image), "failed delete_tag leaves the tag");
        lib.attach(nullptr);
    }
    remove_db(db_path);
}

// Older builds stored "c:\x" and "C:\x" as two files. On Windows loading merges them into the first row, keeping
// the tags of both, so a tag removed later doesn't come back from the other row. Elsewhere case matters.
static void drive_letter_duplicates(const std::filesystem::path &dir)
{
    const std::filesystem::path db_path = dir / "core_test_drive.db";
    remove_db(db_path);
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "set up a database: " + db.last_error());
    }
    sqlite3 *h = nullptr;
    sqlite3_open(db_path.u8string().c_str(), &h);
    const char *sql =
        "INSERT INTO files(id, path, identity) VALUES(1, 'c:\\dup\\a.jpg', NULL), (2, 'c:\\only\\b.jpg', NULL),"
        " (3, 'C:\\dup\\a.jpg', 'id-a');"
        "INSERT INTO tags(id, name) VALUES(1, 'cat'), (2, 'dog');"
        "INSERT INTO file_tags VALUES(1, 1), (1, 2), (2, 1), (3, 1);"
        "INSERT INTO reading_progress VALUES(1, 4, 10, '', 100), (3, 7, 10, 'newer', 200);"
        "INSERT INTO board(id, name, query) VALUES(1, 'b', '');"
        "INSERT INTO board_item(board_id, file_id, x, y, scale, z) VALUES(1, 3, 5.0, 6.0, 1.5, 2);";
    check(sqlite3_exec(h, sql, nullptr, nullptr, nullptr) == SQLITE_OK, "store drive letter duplicates");
    sqlite3_close(h);

    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "load drive letter duplicates: " + db.last_error());
#ifdef _WIN32
        file* a = lib.find_file("C:\\dup\\a.jpg");
        check(lib.get_files().size() == 2 && a, "drive letter duplicates load as one file");
        check(a && a->get_db_id() == 1, "the first row of a duplicate stays");
        check(a && tag_names(a) == std::set<std::string>{"cat", "dog"}, "a merged file keeps the tags of both rows");
        check(a && a->get_identity() == "id-a", "a merged file keeps an identity from either row");
        check(a && a->get_progress() && a->get_progress()->position == 7 && a->get_progress()->location == "newer",
            "a merged file keeps the more recent reading progress");
        check(lib.get_boards().size() == 1 && lib.get_boards()[0]->get_items().size() == 1 &&
            lib.get_boards()[0]->get_items()[0].file_id == 1, "a merged file keeps its place on a board");
        lib.edit_file(a, lib.find_tag("dog"), 0);
#else
        check(lib.get_files().size() == 3, "paths differing in case are different files");
#endif
    }

    std::string rows;
    int links = -1;
    sqlite3_open(db_path.u8string().c_str(), &h);
    sqlite3_stmt *st = nullptr;
    sqlite3_prepare_v2(h, "SELECT id, path, COALESCE(identity, '') FROM files ORDER BY id;", -1, &st, nullptr);
    while(sqlite3_step(st) == SQLITE_ROW)
        rows += std::to_string(sqlite3_column_int64(st, 0)) + " " + reinterpret_cast<const char*>(sqlite3_column_text(st, 1)) +
            " " + reinterpret_cast<const char*>(sqlite3_column_text(st, 2)) + ";";
    sqlite3_finalize(st);
    sqlite3_prepare_v2(h, "SELECT COUNT(*) FROM file_tags;", -1, &st, nullptr);
    if(sqlite3_step(st) == SQLITE_ROW)
        links = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    std::string progress;
    sqlite3_prepare_v2(h, "SELECT file_id, position FROM reading_progress ORDER BY file_id;", -1, &st, nullptr);
    while(sqlite3_step(st) == SQLITE_ROW)
        progress += std::to_string(sqlite3_column_int64(st, 0)) + " " + std::to_string(sqlite3_column_int64(st, 1)) + ";";
    sqlite3_finalize(st);
    sqlite3_close(h);
#ifdef _WIN32
    check(rows == "1 C:\\dup\\a.jpg id-a;2 C:\\only\\b.jpg ;", "the extra row is deleted and drive letters are stored upper case");
    check(links == 2, "links of the extra row are moved, not copied twice");
    check(progress == "1 7;", "the more recent progress moves to the kept row, the older one is deleted");
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "reload merged database: " + db.last_error());
        file* a = lib.find_file("C:\\dup\\a.jpg");
        check(a && tag_names(a) == std::set<std::string>{"cat"}, "a tag removed from a merged file stays removed");
    }
#else
    check(rows == "1 c:\\dup\\a.jpg ;2 c:\\only\\b.jpg ;3 C:\\dup\\a.jpg id-a;", "rows are left as they are");
    check(links == 4, "links are left as they are");
    check(progress == "1 4;3 7;", "reading progress is left as it is");
#endif
    remove_db(db_path);
}

static void touch(const std::filesystem::path &path, const std::string &text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << text;
}

// The sidebar's Library views narrow a search to every file, the untagged ones or the missing ones.
static void library_views(const std::filesystem::path &dir)
{
    library lib;
    fill(lib);
    SearchResult r = lib.search("", LibraryView::All);
    check(r.valid() && r.files.size() == 4, "All files is every visible file");
    r = lib.search("", LibraryView::Untagged);
    check(r.valid() && paths(r.files) == std::set<std::string>{"d.bin"}, "Untagged is the files with no tag");
    r = lib.search("bin", LibraryView::Untagged);
    check(r.valid() && r.files.size() == 1, "text narrows Untagged");
    r = lib.search("photos", LibraryView::Untagged);
    check(r.valid() && r.files.empty(), "Untagged leaves tagged files out of a text search");
    r = lib.search("{-image}", LibraryView::Untagged);
    check(r.valid() && paths(r.files) == std::set<std::string>{"d.bin"}, "a tag group works in Untagged");
    r = lib.search("{image}", LibraryView::Untagged);
    check(r.valid() && r.files.empty(), "a required tag finds nothing in Untagged");
    check(lib.search("{image", LibraryView::Untagged).error == SearchError::UnclosedBrace, "a view keeps query errors");
    check(lib.search("{}", LibraryView::Missing).error == SearchError::BadExpression, "Missing keeps query errors");

    lib.edit_file(lib.find_file("photos/a.jpg"), lib.find_tag("cat"), 0);
    lib.edit_file(lib.find_file("photos/a.jpg"), lib.find_tag("image"), 0);
    r = lib.search("", LibraryView::Untagged);
    check(paths(r.files) == std::set<std::string>{"photos/a.jpg", "d.bin"}, "a file with its last tag removed is untagged");

    const std::filesystem::path root = dir / "core_test_views";
    std::filesystem::remove_all(root);
    const std::string here = (root / "here.jpg").u8string();
    const std::string gone = (root / "gone.jpg").u8string();
    const std::string never = (root / "never existed.txt").u8string();
    touch(root / "here.jpg", "here");
    touch(root / "gone.jpg", "gone");

    library disk;
    disk.edit_file(disk.add_file(here), disk.retrieve_tag("image"), 1);
    disk.edit_file(disk.add_file(gone), disk.retrieve_tag("image"), 1);
    disk.add_file(never);
    std::filesystem::remove(root / "gone.jpg");

    r = disk.search("", LibraryView::Missing);
    check(r.valid() && paths(r.files) == std::set<std::string>{gone, never}, "Missing is the files no longer at their path");
    check(paths(r.files) == paths(disk.missing_files()), "Missing agrees with missing_files");
    r = disk.search("{image}", LibraryView::Missing);
    check(paths(r.files) == std::set<std::string>{gone}, "a tag group narrows Missing");
    r = disk.search("never", LibraryView::Missing);
    check(paths(r.files) == std::set<std::string>{never}, "text narrows Missing");
    r = disk.search("here", LibraryView::Missing);
    check(r.valid() && r.files.empty(), "a file in place isn't missing");
    r = disk.search("", LibraryView::All);
    check(r.files.size() == 3, "All files includes the missing ones");

    touch(root / "gone.jpg", "back");
    r = disk.search("", LibraryView::Missing);
    check(paths(r.files) == std::set<std::string>{never}, "Missing sees the disk as it is now");
    std::filesystem::remove_all(root);
}

static int stored_version(const std::filesystem::path &db_path)
{
    sqlite3 *h = nullptr;
    int v = -1;
    sqlite3_stmt *st = nullptr;
    if(sqlite3_open(db_path.u8string().c_str(), &h) == SQLITE_OK &&
       sqlite3_prepare_v2(h, "PRAGMA user_version;", -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
        v = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    sqlite3_close(h);
    return v;
}

static void identities(const std::filesystem::path &dir)
{
    const std::filesystem::path root = dir / "core_test_identity";
    std::filesystem::remove_all(root);
    const std::string a = (root / "a.txt").u8string();
    const std::string b = (root / "b.txt").u8string();
    const std::string moved = (root / "sub" / "a renamed.txt").u8string();
    touch(root / "a.txt", "a");
    touch(root / "b.txt", "b");

    std::string id = file_identity(a);
    check(!id.empty(), "an existing file has an identity");
    check(file_identity(a) == id, "an identity doesn't change between reads");
    check(file_identity(b) != id, "two files have different identities");
    check(!file_identity(root.u8string()).empty(), "a folder has an identity");
    check(file_identity((root / "none.txt").u8string()).empty(), "a missing file has no identity");
    check(!file_missing(a) && !file_missing(root.u8string()), "existing paths aren't missing");
    check(file_missing((root / "none.txt").u8string()), "a path with nothing is missing");
    check(file_missing((root / "no dir" / "none.txt").u8string()), "a path in a missing folder is missing");
    fat_cache cache;
    check(file_identity(a, &cache) == id && file_identity(b, &cache) == file_identity(b) && cache.fat.size() == 1,
        "identities read with a cache are the same, and the volume is checked once");
    check(!real_path(a).empty() && real_path((root / "." / "a.txt").u8string()) == real_path(a),
        "real_path writes a path in full");
    check(std::filesystem::equivalent(std::filesystem::u8path(real_path(a)), std::filesystem::u8path(a)),
        "real_path leads to the same file");
    check(real_path((root / "none.txt").u8string()).empty(), "a missing file has no real path");
#ifndef _WIN32
    std::filesystem::create_directory_symlink(root, root.parent_path() / "core_test_identity link");
    check(real_path((root.parent_path() / "core_test_identity link" / "a.txt").u8string()) == real_path(a),
        "real_path resolves links");
    std::filesystem::remove(root.parent_path() / "core_test_identity link");
#endif

    std::filesystem::create_directories(root / "sub");
    std::filesystem::rename(root / "a.txt", std::filesystem::u8path(moved));
    check(file_identity(moved) == id, "a renamed and moved file keeps its identity");
    check(file_missing(a), "the old path of a moved file is missing");
    std::filesystem::remove_all(root);
}

// Moved files with a database: identities are stored, missing files are listed, found again and relinked.
static void moved_files(const std::filesystem::path &dir)
{
    const std::filesystem::path root = dir / "core_test_moved";
    const std::filesystem::path db_path = dir / "core_test_moved.db";
    std::filesystem::remove_all(root);
    remove_db(db_path);
    const std::string a = (root / "a.txt").u8string();
    const std::string b = (root / "b.txt").u8string();
    const std::string c = (root / "c.txt").u8string();
    const std::string gone = (root / "gone.txt").u8string();
    const std::string a_moved = (root / "sub" / "a moved.txt").u8string();
    const std::string c_moved = (root / "c moved.txt").u8string();
    touch(root / "a.txt", "a");
    touch(root / "b.txt", "b");
    touch(root / "c.txt", "c");
    touch(root / "gone.txt", "gone");

    {
        database db;
        check(db.open(db_path), "open moved files database: " + db.last_error());
        library lib;
        check(open_library(lib, db), "set up moved files database: " + db.last_error());
        lib.edit_file(lib.add_file(a), lib.retrieve_tag("image"), 1);
        lib.add_file(b);
        lib.add_file(c);
        lib.add_file(gone);
        lib.add_file((root / "never existed.txt").u8string());
        check(lib.find_file(a)->get_identity() == file_identity(a), "adding a file with a database records its identity");
        check(lib.find_file((root / "never existed.txt").u8string())->get_identity().empty(), "a file that isn't there gets no identity");
        check(lib.missing_files().size() == 1, "only the file that never existed is missing");
        check(db.last_error().empty(), "adding files writes without errors: " + db.last_error());
    }

    std::filesystem::create_directories(root / "sub");
    std::filesystem::rename(std::filesystem::u8path(a), std::filesystem::u8path(a_moved));
    std::filesystem::rename(std::filesystem::u8path(c), std::filesystem::u8path(c_moved));
    std::filesystem::remove(std::filesystem::u8path(gone));

    {
        database db;
        check(db.open(db_path), "reopen moved files database: " + db.last_error());
        library lib;
        check(open_library(lib, db), "load moved files database: " + db.last_error());
        file* fa = lib.find_file(a);
        file* fc = lib.find_file(c);
        check(fa && fa->get_identity() == file_identity(a_moved), "identities are loaded from the database");
        check(paths(lib.missing_files()) == std::set<std::string>{a, c, gone, (root / "never existed.txt").u8string()},
            "moved and deleted files are missing");

        // c's new path is already in the library, so only a is offered.
        lib.add_file(c_moved);
        std::vector<moved_file> found = lib.find_moved(root.u8string());
        check(found.size() == 1 && found[0].f == fa && found[0].new_path == a_moved, "find_moved finds a moved file");
        check(lib.find_file(a) == fa, "find_moved changes nothing");
        check(lib.find_moved((root / "sub").u8string()).size() == 1, "find_moved searches a subfolder");
        std::error_code scan_error;
        check(lib.find_moved((root / "no such folder").u8string(), &scan_error).empty(), "find_moved in a missing folder finds nothing");
        check(bool(scan_error), "find_moved reports a folder it can't read");
        check(lib.find_moved(root.u8string(), &scan_error).size() == 1 && !scan_error, "a complete search reports no error");
#ifdef __linux__
        std::vector<std::string> mounts;
        check(mount_points(mounts) && std::count(mounts.begin(), mounts.end(), "/") > 0, "mount_points lists /");
        // /proc is its own volume, with no missing file on it.
        auto volume = [](const std::string &path) {std::string id = file_identity(path); return id.substr(0, id.find(':'));};
        if(volume("/proc") != volume(a_moved))
        {
            check(lib.find_moved("/proc", &scan_error).empty() && scan_error == std::errc::cross_device_link,
                "find_moved on another volume reports it without searching");
        }
#endif

        check(!lib.relink(fc, c_moved), "relinking to a path already in the library fails");
        check(lib.find_file(c) == fc, "a refused relink changes nothing");
        check(!lib.relink(nullptr, a_moved), "relinking nullptr fails");
        library other;
        file* foreign = other.add_file(a);
        check(!lib.relink(foreign, a_moved), "relinking another library's file fails");

        check(lib.relink(fa, a_moved), "relink a moved file");
        check(lib.find_file(a) == nullptr && lib.find_file(a_moved) == fa, "relink updates lookup");
        check(fa->get_path() == a_moved && fa->tagged(lib.find_tag("image")), "relink changes the path and keeps the tags");
        check(lib.find_moved(root.u8string()).empty(), "a relinked file isn't offered again");
        check(db.last_error().empty(), "relink writes without errors: " + db.last_error());
    }
    {
        database db;
        check(db.open(db_path), "reopen relinked database: " + db.last_error());
        library lib;
        check(open_library(lib, db), "load relinked database: " + db.last_error());
        file* fa = lib.find_file(a_moved);
        check(fa && lib.find_file(a) == nullptr, "a relink is saved");
        check(fa && fa->tagged(lib.find_tag("image")) && fa->get_identity() == file_identity(a_moved), "a saved relink keeps tags and identity");

        db.close();
        file* fb = lib.find_file(b);
        check(!lib.relink(fb, c), "relink fails when the database does");
        check(lib.find_file(b) == fb && fb->get_path() == b, "a failed relink leaves the file");
        lib.attach(nullptr);
    }
    remove_db(db_path);
    std::filesystem::remove_all(root);
}

// A volume mounted inside a folder on another volume is searched by find_moved. Mounting needs root on Linux,
// so the test is skipped elsewhere.
static void mounted_inside(const std::filesystem::path &dir)
{
#ifdef __linux__
    namespace fs = std::filesystem;
    const fs::path root = dir / "core_test_mounts";
    fs::remove_all(root);
    fs::create_directories(root / "vol");
    fs::create_directories(root / "empty");
    if(mount("corpus-test", (root / "vol").c_str(), "tmpfs", 0, nullptr) != 0)
    {
        std::cout << "skipped: mounted volume test (mounting needs root)\n";
        fs::remove_all(root);
        return;
    }
    const std::string a = (root / "vol" / "a.txt").u8string();
    const std::string moved = (root / "vol" / "sub" / "a.txt").u8string();
    touch(root / "vol" / "a.txt", "a");
    fs::create_directory_symlink(root, dir / "core_test_mounts link");

    library lib;
    file* fa = lib.add_file(a);
    lib.record_identities();
    fs::create_directories(root / "vol" / "sub");
    fs::rename(fs::u8path(a), fs::u8path(moved));

    auto volume = [](const std::string &path) {std::string id = file_identity(path); return id.substr(0, id.find(':'));};
    check(volume(root.u8string()) != volume(moved), "a tmpfs mount is its own volume");
    std::error_code scan_error;
    std::vector<moved_file> found = lib.find_moved(root.u8string(), &scan_error);
    check(found.size() == 1 && found[0].f == fa && found[0].new_path == moved && !scan_error,
        "find_moved searches a volume mounted inside the folder");
    found = lib.find_moved((dir / "core_test_mounts link").u8string(), &scan_error);
    check(found.size() == 1 && found[0].f == fa && !scan_error, "find_moved finds mounts inside a linked folder");
    check(lib.find_moved((root / "empty").u8string(), &scan_error).empty() && scan_error == std::errc::cross_device_link,
        "find_moved on a folder with no matching mount reports the wrong volume");

    umount2((root / "vol").c_str(), MNT_DETACH);
    fs::remove(dir / "core_test_mounts link");
    fs::remove_all(root);
#else
    (void)dir;
#endif
}

// A version 1 database (no identities) is upgraded in place when opened, keeping everything in it.
static void migration(const std::filesystem::path &dir)
{
    const std::filesystem::path root = dir / "core_test_migration";
    const std::filesystem::path db_path = dir / "core_test_v1.db";
    std::filesystem::remove_all(root);
    remove_db(db_path);
    const std::string a = (root / "a.txt").u8string();
    touch(root / "a.txt", "a");

    sqlite3 *h = nullptr;
    sqlite3_open(db_path.u8string().c_str(), &h);
    const char *sql =
        "CREATE TABLE files(id INTEGER PRIMARY KEY, path TEXT NOT NULL UNIQUE);"
        "CREATE TABLE tags(id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE);"
        "CREATE TABLE file_tags(file_id INTEGER NOT NULL REFERENCES files(id) ON DELETE CASCADE,"
        " tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE, PRIMARY KEY(file_id, tag_id)) WITHOUT ROWID;"
        "CREATE INDEX file_tags_tag ON file_tags(tag_id);"
        "INSERT INTO files(id, path) VALUES(2, 'gone.txt');"
        "INSERT INTO tags(id, name) VALUES(1, 'image');"
        "PRAGMA user_version = 1;";
    check(sqlite3_exec(h, sql, nullptr, nullptr, nullptr) == SQLITE_OK, "create a version 1 database");
    // The path is bound, not pasted into the SQL: it may hold a quote (a user folder like O'Brien).
    sqlite3_stmt *st = nullptr;
    sqlite3_prepare_v2(h, "INSERT INTO files(id, path) VALUES(1, ?1);", -1, &st, nullptr);
    sqlite3_bind_text(st, 1, a.c_str(), -1, SQLITE_TRANSIENT);
    check(sqlite3_step(st) == SQLITE_DONE, "store a file in the version 1 database");
    sqlite3_finalize(st);
    check(sqlite3_exec(h, "INSERT INTO file_tags VALUES(1, 1);", nullptr, nullptr, nullptr) == SQLITE_OK,
        "tag a file in the version 1 database");
    sqlite3_close(h);

    {
        // The first start of a newer version backs the old catalog up before it is upgraded.
        check(database::file_version(db_path) == 1, "file_version reads an old catalog without upgrading it");
        check(database::file_version(root / "no.db") == 0, "file_version of a missing file is 0");
        backup_result before = backup_before_upgrade(db_path, root / "backups");
        check(before.ok && before.made && std::filesystem::exists(before.file), "a backup is made before the upgrade: " + before.error);
        check(database::file_version(before.file) == 1 && database::file_version(db_path) == 1,
            "the backup is the old catalog and the original is untouched");
    }
    {
        database db;
        check(db.open(db_path), "open a version 1 database: " + db.last_error());
        check(!db.is_new(), "an upgraded database isn't new");
        check(stored_version(db_path) == database::schema_version, "opening upgrades the schema version");
        library lib;
        check(open_library(lib, db), "load an upgraded database: " + db.last_error());
        file* fa = lib.find_file(a);
        check(fa && fa->tagged(lib.find_tag("image")) && lib.get_files().size() == 2, "the upgrade keeps files, tags and links");
        check(fa && fa->get_identity().empty(), "files stored before the upgrade have no identity");
        check(fa && !fa->get_progress(), "files stored before the upgrade have no reading progress");
        reading_progress p;
        p.position = 2;
        check(lib.set_progress(fa, p), "an upgraded database stores reading progress: " + db.last_error());

        check(db.begin(), "begin recording identities: " + db.last_error());
        check(lib.record_identities() == 1, "record_identities records files still in place");
        check(db.commit(), "commit identities: " + db.last_error());
        check(fa && fa->get_identity() == file_identity(a), "record_identities sets the identity");
        check(lib.record_identities() == 0, "record_identities skips files whose identity is up to date");

        // Saving through a temporary file renamed over the original gives the path a new identity.
        touch(root / "a.tmp", "a, saved again");
        std::filesystem::rename(root / "a.tmp", root / "a.txt");
        check(fa && file_identity(a) != fa->get_identity(), "a file renamed over another has its own identity");
        check(lib.record_identities() == 1, "record_identities records the identity of a replaced file");
        check(fa && fa->get_identity() == file_identity(a), "record_identities refreshes a changed identity");
    }
    {
        database db;
        check(db.open(db_path), "reopen an upgraded database: " + db.last_error());
        library lib;
        check(open_library(lib, db), "load an upgraded database again: " + db.last_error());
        check(lib.find_file(a) && lib.find_file(a)->get_identity() == file_identity(a), "recorded identities are saved");
        check(lib.find_file(a) && lib.find_file(a)->get_progress() && lib.find_file(a)->get_progress()->position == 2,
            "progress stored after an upgrade is saved");
    }
    check(stored_version(db_path) == database::schema_version, "an upgraded database stays upgraded");

    // In memory only, record_identities works the same.
    library mem;
    file* m = mem.add_file(a);
    check(m->get_identity().empty(), "without a database, add_file doesn't read the identity");
    check(mem.record_identities() == 1 && m->get_identity() == file_identity(a), "record_identities without a database");

    remove_db(db_path);
    std::filesystem::remove_all(root);
}

static int count_rows(const std::filesystem::path &db_path, const char *table)
{
    sqlite3 *h = nullptr;
    int n = -1;
    sqlite3_stmt *st = nullptr;
    std::string sql = std::string("SELECT COUNT(*) FROM ") + table + ";";
    if(sqlite3_open(db_path.u8string().c_str(), &h) == SQLITE_OK &&
       sqlite3_prepare_v2(h, sql.c_str(), -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
        n = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    sqlite3_close(h);
    return n;
}

static reading_progress page(std::int64_t position, std::int64_t length, std::int64_t last_read = 0,
    const std::string &location = "")
{
    reading_progress p;
    p.position = position;
    p.length = length;
    p.last_read = last_read;
    p.location = location;
    return p;
}

// Reading progress: checked, listed by recency, saved, kept by a relink and gone with the file.
static void reading_progress_tests(const std::filesystem::path &dir)
{
    library mem;
    file* a = mem.add_file("books/a.pdf");
    file* b = mem.add_file("books/b.cbz");
    file* c = mem.add_file("books/c.epub");
    mem.add_file("books/unread.pdf");
    check(!a->get_progress() && mem.recently_read().empty(), "a new file has no reading progress");

    check(!mem.set_progress(a, page(-1, 10)), "a negative position is refused");
    check(!mem.set_progress(a, page(10, 10)), "a position past the last page is refused");
    check(!mem.set_progress(a, page(0, -1)), "a negative length is refused");
    check(!a->get_progress(), "refused progress isn't recorded");
    check(!mem.set_progress(nullptr, page(0, 1)), "setting the progress of nullptr fails");
    library other;
    file* foreign = other.add_file("books/a.pdf");
    check(!mem.set_progress(foreign, page(0, 1)) && !foreign->get_progress(), "setting another library's file fails");

    std::int64_t before = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    check(mem.set_progress(a, page(9, 10)), "the last page is a valid position");
    check(a->get_progress() && a->get_progress()->position == 9 && a->get_progress()->length == 10,
        "set_progress records the position and length");
    check(a->get_progress() && a->get_progress()->last_read >= before, "a last_read of 0 is stamped with now");
    check(mem.set_progress(b, page(500, 0, 100)), "a file with an unknown length takes any position");
    check(mem.set_progress(c, page(0, 0, 200, "chapter3#p12")), "a location is recorded");
    check(c->get_progress() && c->get_progress()->location == "chapter3#p12" && c->get_progress()->last_read == 200,
        "a given last_read is kept");

    std::vector<file*> recent = mem.recently_read();
    check(recent.size() == 3 && recent[0] == a && recent[1] == c && recent[2] == b, "recently_read lists the most recent first");
    recent = mem.recently_read(2);
    check(recent.size() == 2 && recent[0] == a && recent[1] == c, "recently_read stops at the limit");
    check(mem.set_progress(b, page(3, 0, 200)) && mem.recently_read()[1] == b,
        "files read at the same time are listed by path");

    check(mem.clear_progress(c) && !c->get_progress(), "clear_progress forgets it");
    check(mem.clear_progress(c), "clearing a file with no progress succeeds");
    check(!mem.clear_progress(foreign) && !mem.clear_progress(nullptr), "clearing another library's file fails");
    check(mem.recently_read().size() == 2, "a cleared file isn't listed");
    mem.remove_file(b);
    check(mem.recently_read().size() == 1, "a removed file isn't listed");

    // With a database.
    const std::filesystem::path root = dir / "core_test_progress";
    const std::filesystem::path db_path = dir / "core_test_progress.db";
    std::filesystem::remove_all(root);
    remove_db(db_path);
    const std::string x = (root / "x.pdf").u8string();
    const std::string y = (root / "y.pdf").u8string();
    const std::string x_moved = (root / "sub" / "x.pdf").u8string();
    touch(root / "x.pdf", "x");
    touch(root / "y.pdf", "y");
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "set up a progress database: " + db.last_error());
        check(lib.set_progress(lib.add_file(x), page(4, 12, 300, "loc")), "set progress with a database");
        check(lib.set_progress(lib.add_file(y), page(1, 2, 100)), "set progress of a second file");
        check(lib.set_progress(lib.find_file(x), page(5, 12, 400, "loc")), "set progress again replaces it");
        check(count_rows(db_path, "reading_progress") == 2, "one progress row per file");
        check(db.last_error().empty(), "progress writes without errors: " + db.last_error());
    }
    std::filesystem::create_directories(root / "sub");
    std::filesystem::rename(std::filesystem::u8path(x), std::filesystem::u8path(x_moved));
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "load a progress database: " + db.last_error());
        file* fx = lib.find_file(x);
        const reading_progress *p = fx ? fx->get_progress() : nullptr;
        check(p && p->position == 5 && p->length == 12 && p->location == "loc" && p->last_read == 400,
            "progress is loaded from the database");
        check(lib.recently_read().size() == 2 && lib.recently_read()[0] == fx, "loaded progress is listed by recency");
        std::vector<moved_file> found = lib.find_moved(root.u8string());
        check(found.size() == 1 && lib.relink(found[0].f, found[0].new_path), "relink a read file");
        check(fx->get_progress() && fx->get_progress()->position == 5, "a relinked file keeps its progress");
        check(lib.remove_file(lib.find_file(y)), "remove a read file");
        check(count_rows(db_path, "reading_progress") == 1, "a removed file's progress row is gone");

        db.close();
        check(!lib.set_progress(fx, page(6, 12)), "set_progress fails when the database does");
        check(fx->get_progress()->position == 5, "a failed set_progress leaves the progress");
        check(!lib.clear_progress(fx), "clear_progress fails when the database does");
        check(fx->get_progress() != nullptr, "a failed clear_progress leaves the progress");
        lib.attach(nullptr);
    }
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "reload a progress database: " + db.last_error());
        file* fx = lib.find_file(x_moved);
        check(fx && fx->get_progress() && fx->get_progress()->position == 5, "a relinked file's progress is saved");
        check(lib.get_files().size() == 1, "the removed file stays removed");
        check(fx && lib.clear_progress(fx), "clear progress with a database");
        check(count_rows(db_path, "reading_progress") == 0, "clear_progress deletes the row");
    }
    remove_db(db_path);
    std::filesystem::remove_all(root);
}

static std::set<std::string> paths(const std::vector<scanned_file> &files)
{
    std::set<std::string> out;
    for(const scanned_file &s : files)
    {
        out.insert(s.path);
    }
    return out;
}

// scan_folder lists nested files once, and add_files saves the new ones all or none.
static void folder_import(const std::filesystem::path &dir)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::absolute(dir / "core_test_import").lexically_normal();
    const fs::path db_path = dir / "core_test_import.db";
    fs::remove_all(root);
    remove_db(db_path);
    const std::string a = (root / "a.txt").u8string();
    const std::string b = (root / "sub" / "b.txt").u8string();
    const std::string c = (root / "sub" / "deep" / "c.txt").u8string();
    const std::string d = (root / fs::u8path(u8"fotos ação") / fs::u8path(u8"日本.jpg")).u8string();
    touch(root / "a.txt", "a");
    touch(root / "sub" / "b.txt", "b");
    touch(root / "sub" / "deep" / "c.txt", "c");
    touch(fs::u8path(d), "d");
    fs::create_directories(root / "empty");
    std::set<std::string> expected{a, b, c, d};
    // Files the system keeps for itself aren't imported.
    touch(root / "desktop.ini", "s");
    touch(root / "sub" / "thumbs.DB", "s");
    touch(root / "sub" / "deep" / ".DS_Store", "s");
    int system_files = 3;
#ifdef _WIN32
    touch(root / "hidden.dat", "s");
    touch(root / "$RECYCLE.BIN" / "deleted.txt", "s");
    const DWORD hidden_system = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
    SetFileAttributesW((root / "hidden.dat").c_str(), hidden_system);
    SetFileAttributesW((root / "$RECYCLE.BIN").c_str(), hidden_system | FILE_ATTRIBUTE_DIRECTORY);
    system_files += 2;
#endif

    // A link back to the folder would loop forever if it were followed.
    std::error_code link_error;
    fs::create_directory_symlink(root, root / "sub" / "loop", link_error);

    std::size_t calls = 0;
    std::size_t last = 0;
    folder_scan scan = scan_folder(root.u8string(), nullptr, [&](std::size_t found, const std::string &current)
    {
        calls++;
        last = found;
        check(expected.count(current) == 1, "progress names a file being imported: " + current);
    });
    check(!scan.error && !scan.cancelled && scan.unreadable == 0, "a readable folder scans without errors");
    check(paths(scan.files) == expected, "scan_folder finds nested files once, and no folders");
    check(scan.skipped == system_files, "scan_folder skips and counts system files");
    check(std::is_sorted(scan.files.begin(), scan.files.end(),
        [](const scanned_file &x, const scanned_file &y) {return x.path < y.path;}), "scanned files are sorted");
    check(calls == 4 && last == 4, "progress is reported for every file");
    bool identities = true;
    for(const scanned_file &s : scan.files)
    {
        identities = identities && s.identity == file_identity(s.path);
    }
    check(identities, "scan_folder reads identities");
    check(paths(scan_folder((root / "sub" / ".." / ".").u8string()).files) == expected,
        "scanned paths are normalized");

    folder_scan missing = scan_folder((root / "nothing here").u8string());
    check(missing.error && missing.files.empty(), "a missing folder reports an error");

    // Cancelling stops the scan, before it starts or as it goes.
    std::atomic<bool> cancel{true};
    folder_scan cancelled = scan_folder(root.u8string(), &cancel);
    check(cancelled.cancelled && cancelled.files.empty(), "a scan cancelled up front finds nothing");
    cancel = false;
    cancelled = scan_folder(root.u8string(), &cancel, [&](std::size_t, const std::string &) {cancel = true;});
    check(cancelled.cancelled && cancelled.files.size() == 1, "a scan stops as soon as it is cancelled");

#ifndef _WIN32
    // A folder that can't be listed is skipped (root reads everything, so this only runs as a normal user).
    fs::create_directories(root / "locked");
    touch(root / "locked" / "e.txt", "e");
    fs::permissions(root / "locked", fs::perms::none);
    std::error_code locked_error;
    fs::directory_iterator probe(root / "locked", locked_error);
    if(locked_error)
    {
        folder_scan partial = scan_folder(root.u8string());
        check(partial.unreadable == 1 && !partial.error && paths(partial.files) == expected,
            "an unreadable subfolder is skipped and counted");
    }
    fs::permissions(root / "locked", fs::perms::owner_all);
    fs::remove_all(root / "locked");
#endif

    {
        database db;
        check(db.open(db_path), "open import database: " + db.last_error());
        library lib;
        check(open_library(lib, db), "set up import database: " + db.last_error());
        file* fa = lib.add_file(a);
        check(lib.add_files(scan.files) == 3, "add_files adds only files not in the library yet");
        check(lib.find_file(a) == fa && paths(lib.get_files()) == expected, "add_files keeps the files already there");
        check(paths(lib.search("").files) == expected, "imported files are found");
        check(lib.add_files(scan.files) == 0, "importing again adds nothing");
        check(db.last_error().empty(), "add_files writes without errors: " + db.last_error());
    }
    {
        database db;
        check(db.open(db_path), "reopen import database: " + db.last_error());
        library lib;
        check(open_library(lib, db), "load import database: " + db.last_error());
        check(paths(lib.get_files()) == expected, "imported files are saved");
        file* fd = lib.find_file(d);
        check(fd && !fd->get_identity().empty() && fd->get_identity() == file_identity(d), "imported identities are saved");

        // Any failed insert rolls the whole import back.
        lib.remove_file(lib.find_file(b));
        lib.remove_file(lib.find_file(c));
        sqlite3 *h = nullptr;
        sqlite3_open(db_path.u8string().c_str(), &h);
        check(sqlite3_exec(h, "CREATE TRIGGER no_c BEFORE INSERT ON files WHEN NEW.path LIKE '%c.txt'"
            " BEGIN SELECT RAISE(ABORT, 'no c'); END;", nullptr, nullptr, nullptr) == SQLITE_OK, "add a failing trigger");
        check(lib.add_files(scan.files) == -1 && !db.last_error().empty(), "add_files fails when an insert does");
        check(lib.find_file(b) == nullptr && lib.find_file(c) == nullptr && lib.get_files().size() == 2,
            "a failed import leaves the library as it was");
        db.clear_error();
        sqlite3_exec(h, "DROP TRIGGER no_c;", nullptr, nullptr, nullptr);
        sqlite3_close(h);

        db.close();
        check(lib.add_files(scan.files) == -1 && lib.get_files().size() == 2, "add_files fails when the database is closed");
        lib.attach(nullptr);
    }
    {
        database db;
        check(db.open(db_path), "reopen after a failed import: " + db.last_error());
        library lib;
        check(open_library(lib, db), "load after a failed import: " + db.last_error());
        check(paths(lib.get_files()) == std::set<std::string>{a, d}, "a failed import saves nothing");
    }

    // In memory only: the new files have no tags.
    library mem;
    mem.edit_file(mem.add_file(a), mem.retrieve_tag("image"), 1);
    check(mem.add_files(scan.files) == 3 && mem.get_files().size() == 4, "add_files without a database");
    check(paths(mem.search("{image}").files) == std::set<std::string>{a}, "imported files are untagged");

    remove_db(db_path);
    fs::remove_all(root);
}

// Windows only takes paths past MAX_PATH (260 characters) with the \\?\ prefix.
static std::filesystem::path long_name(const std::filesystem::path &path)
{
#ifdef _WIN32
    return std::filesystem::path(L"\\\\?\\" + path.wstring());
#else
    return path;
#endif
}

// Folders and files past MAX_PATH are scanned too, with their identities.
static void long_paths(const std::filesystem::path &dir)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::absolute(dir / "core_test_long").lexically_normal();
    std::vector<fs::path> levels{root};
    while(levels.back().native().size() < 300)
    {
        levels.push_back(levels.back() / (std::string(40, 'd') + std::to_string(levels.size())));
    }
    const fs::path deep = levels.back() / "long.txt";
    std::error_code ec;
    bool made = true;
    for(const fs::path &level : levels)
    {
        made = (fs::create_directory(long_name(level), ec) || !ec) && made;
    }
    std::ofstream(long_name(deep)) << "x";
    check(made && file_identity(deep.u8string()) != "", "create a file past MAX_PATH");

    folder_scan scan = scan_folder(root.u8string());
    check(!scan.error && scan.unreadable == 0 && paths(scan.files) == std::set<std::string>{deep.u8string()},
        "scan_folder lists folders past MAX_PATH");
    check(!scan.files.empty() && !scan.files[0].identity.empty(), "scan_folder reads identities past MAX_PATH");

    check(!file_missing(deep.u8string()), "a file past MAX_PATH isn't reported missing");
    check(file_missing((levels.back() / "none.txt").u8string()), "a missing file past MAX_PATH is missing");

    // std::filesystem can't list them on Windows, so remove_all can't either.
    fs::remove(long_name(deep), ec);
    for(auto level = levels.rbegin(); level != levels.rend(); ++level)
    {
        fs::remove(long_name(*level), ec);
    }
}

// remove_files: many files at once, in memory and with a database, all or nothing.
static void bulk_removal(const std::filesystem::path &dir)
{
    library lib;
    fill(lib);
    file* a = lib.find_file("photos/a.jpg");
    file* c = lib.find_file("docs/c.txt");
    library other;
    file* foreign = other.add_file("photos/b.png");
    check(lib.remove_files({a, a, nullptr, foreign, c}) == 2, "remove_files skips repeats, nullptr and other libraries' files");
    check(lib.get_files().size() == 2 && lib.get_files()[0]->get_path() == "photos/b.png" &&
        lib.get_files()[1]->get_path() == "d.bin", "remove_files keeps the order of the files left");
    check(!lib.find_file("photos/a.jpg") && !lib.find_file("docs/c.txt"), "removed files can't be found");
    check(paths(lib.find_tag("image")->get_files()) == std::set<std::string>{"photos/b.png"}, "removed files leave their tags");
    check(lib.find_tag("cat")->get_files().empty() && lib.find_tag("document")->get_files().empty(),
        "remove_files keeps tags left with no file");
    check(lib.remove_files({}) == 0, "removing nothing");
    check(other.find_file("photos/b.png") == foreign, "another library's file is untouched");

    const std::filesystem::path db_path = dir / "core_test_bulk.db";
    remove_db(db_path);
    {
        database db;
        library l2;
        check(db.open(db_path) && open_library(l2, db), "open database for remove_files: " + db.last_error());
        fill(l2);
        check(l2.remove_files({l2.find_file("photos/a.jpg"), l2.find_file("d.bin")}) == 2, "remove_files with a database");
        check(db.last_error().empty(), "remove_files writes without errors: " + db.last_error());
        db.close();
        file* b = l2.find_file("photos/b.png");
        check(l2.remove_files({b, l2.find_file("docs/c.txt")}) == -1, "remove_files fails when the database does");
        check(l2.find_file("photos/b.png") == b && l2.get_files().size() == 2 && b->get_tags().size() == 2,
            "a failed remove_files changes nothing");
        l2.attach(nullptr);
    }
    {
        database db;
        library l3;
        check(db.open(db_path) && open_library(l3, db), "reload after remove_files: " + db.last_error());
        check(paths(l3.get_files()) == std::set<std::string>{"photos/b.png", "docs/c.txt"}, "removed files stay removed");
        check(l3.find_tag("cat") && l3.find_tag("cat")->get_files().empty(), "removed files' links are gone");
    }
    remove_db(db_path);
}

// snapshot_files and restore_files: removed files come back with their tags, progress and row ids.
static void restoring(const std::filesystem::path &dir)
{
    library lib;
    fill(lib);
    library other;
    file* foreign = other.add_file("x.jpg");
    std::vector<file_snapshot> snaps = lib.snapshot_files({lib.find_file("photos/a.jpg"), lib.find_file("docs/c.txt"), foreign});
    check(snaps.size() == 2 && snaps[0].path == "photos/a.jpg" && std::set<std::string>(snaps[0].tags.begin(), snaps[0].tags.end()) ==
        std::set<std::string>{"image", "cat"}, "snapshot_files takes down paths and tags, skipping other libraries' files");
    lib.remove_files({lib.find_file("photos/a.jpg"), lib.find_file("docs/c.txt")});
    lib.delete_tag(lib.find_tag("cat"));
    lib.create_tag("DOCUMENT");  // still there: keeps its own spelling
    check(lib.restore_files(snaps) == 2, "restore_files puts files back");
    file* a = lib.find_file("photos/a.jpg");
    check(a && tag_names(a) == std::set<std::string>{"image", "cat"}, "a restored file has its tags, a deleted one made again");
    check(lib.find_tag("cat") && paths(lib.find_tag("cat")->get_files()) == std::set<std::string>{"photos/a.jpg"},
        "a tag made again links back to the file");
    check(paths(lib.find_tag("image")->get_files()) == std::set<std::string>{"photos/a.jpg", "photos/b.png"}, "an existing tag gets the file back");
    file* c = lib.find_file("docs/c.txt");
    check(c && tag_names(c) == std::set<std::string>{"document"}, "a tag that is there keeps its spelling");
    check(lib.restore_files(snaps) == 0 && lib.get_files().size() == 4, "files already there are skipped");

    const std::filesystem::path db_path = dir / "core_test_restore.db";
    remove_db(db_path);
    {
        database db;
        library l2;
        check(db.open(db_path) && open_library(l2, db), "open database for restore_files: " + db.last_error());
        fill(l2);
        file* b = l2.find_file("photos/b.png");
        reading_progress p;
        p.position = 3;
        p.length = 10;
        p.last_read = 1700000000;
        l2.set_progress(b, p);
        std::int64_t b_id = b->get_db_id();
        std::int64_t d_id = l2.find_file("d.bin")->get_db_id();
        std::vector<file_snapshot> s2 = l2.snapshot_files({b, l2.find_file("d.bin")});
        check(l2.remove_files({b, l2.find_file("d.bin")}) == 2, "remove before restoring");
        l2.delete_tag(l2.find_tag("dog"));
        // d.bin had the highest row id: a new file takes it.
        file* e = l2.add_file("e.txt");
        check(e && e->get_db_id() == d_id, "a new file reuses the last row id");
        check(l2.restore_files(s2) == 2, "restore_files with a database");
        check(db.last_error().empty(), "restore_files writes without errors: " + db.last_error());
        b = l2.find_file("photos/b.png");
        check(b && b->get_db_id() == b_id, "a restored file gets its row id back when it is free");
        check(l2.find_file("d.bin") && l2.find_file("d.bin")->get_db_id() != d_id && l2.find_file("d.bin")->get_db_id() != 0,
            "a restored file whose row id was taken gets a new one");
        check(b && b->get_progress() && b->get_progress()->position == 3 && b->get_progress()->last_read == 1700000000,
            "a restored file keeps its reading progress");

        std::vector<file_snapshot> s3 = l2.snapshot_files({l2.find_file("docs/c.txt")});
        l2.remove_files({l2.find_file("docs/c.txt")});
        db.close();
        check(l2.restore_files(s3) == -1 && !l2.find_file("docs/c.txt"), "a failed restore_files changes nothing");
        l2.attach(nullptr);
    }
    {
        database db;
        library l3;
        check(db.open(db_path) && open_library(l3, db), "reload after restore_files: " + db.last_error());
        file* b = l3.find_file("photos/b.png");
        check(b && tag_names(b) == std::set<std::string>{"image", "dog"}, "restored links are saved");
        check(b && b->get_progress() && b->get_progress()->length == 10, "restored progress is saved");
        check(paths(l3.get_files()) == std::set<std::string>{"photos/a.jpg", "photos/b.png", "d.bin", "e.txt"},
            "restored files are saved");
    }
    remove_db(db_path);
}

// Mutators report a database failure and leave memory as it was.
static void write_failures(const std::filesystem::path &dir)
{
    const std::filesystem::path db_path = dir / "core_test_write_failures.db";
    remove_db(db_path);
    database db;
    library lib;
    check(db.open(db_path) && open_library(lib, db), "open database for write failures: " + db.last_error());
    fill(lib);
    file* a = lib.find_file("photos/a.jpg");
    tag* dog = lib.find_tag("dog");
    db.close();

    check(lib.add_file("new.jpg") == nullptr && !lib.find_file("new.jpg") && lib.get_files().size() == 4,
        "add_file fails when the database does, adding nothing");
    check(!db.last_error().empty(), "a failed write leaves an error for the caller");
    db.clear_error();
    check(lib.add_file("photos/a.jpg") == a, "add_file of a path already there needs no write");
    check(lib.create_tag("new") == nullptr && lib.retrieve_tag("new") == nullptr && !lib.find_tag("new") &&
        lib.get_tags().size() == 4, "create_tag and retrieve_tag fail when the database does");
    check(lib.retrieve_tag("DOG") == dog, "retrieve_tag of a tag already there needs no write");
    check(!lib.edit_file(a, dog, 1) && !a->tagged(dog) && dog->get_files().size() == 1, "a failed tagging changes nothing");
    check(!lib.edit_file(a, lib.find_tag("cat"), 0) && a->tagged(lib.find_tag("cat")), "a failed untagging changes nothing");
    check(lib.edit_file(a, dog, 0), "untagging a tag the file doesn't have needs no write");
    lib.attach(nullptr);
    remove_db(db_path);
}

// Tag rows whose names differ only in case, from older builds, are merged into the oldest one when loading.
static void tag_case_duplicates(const std::filesystem::path &dir)
{
    const std::filesystem::path db_path = dir / "core_test_tag_case.db";
    remove_db(db_path);
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "set up tag case database: " + db.last_error());
        std::int64_t x = db.insert_file("x.jpg");
        std::int64_t y = db.insert_file("y.jpg");
        std::int64_t beach = db.insert_tag("Beach");
        std::int64_t lower = db.insert_tag("beach");
        std::int64_t upper = db.insert_tag("BEACH");
        db.insert_tag("Praia");
        check(beach && lower && upper && beach != lower && lower != upper, "the old schema allowed case variants");
        db.link(x, beach);
        db.link(y, lower);
        db.link(x, upper);
        check(db.last_error().empty(), "write case variants: " + db.last_error());
        lib.attach(nullptr);
    }
    for(int pass = 0; pass < 2; ++pass)
    {
        const std::string label = pass ? " (reloaded)" : "";
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "load tag case variants: " + db.last_error());
        check(lib.get_tags().size() == 2, "case variants load as one tag" + label);
        tag* t = lib.find_tag("bEaCh");
        check(t && t->get_id() == "Beach", "the oldest spelling stays" + label);
        check(t && paths(t->get_files()) == std::set<std::string>{"x.jpg", "y.jpg"}, "the merged tag has every file once" + label);
        check(lib.find_file("x.jpg")->get_tags().size() == 1, "a file with two variants has the tag once" + label);
        check(lib.retrieve_tag("BEACH") == t && lib.get_tags().size() == 2, "retrieve_tag finds the merged tag" + label);
        lib.attach(nullptr);
    }
    check(count_rows(db_path, "tags") == 2 && count_rows(db_path, "file_tags") == 2, "the extra rows are gone from the database");
    remove_db(db_path);
}

// Tag names, renaming and merging, bulk edits, and folder names as tags.
static void tagging_core(const std::filesystem::path &dir)
{
    check(is_valid_tag_name("cat") && is_valid_tag_name("Ação") && is_valid_tag_name("a-b"), "ordinary names are valid");
    check(!is_valid_tag_name("") && !is_valid_tag_name("a b") && !is_valid_tag_name("-x") && !is_valid_tag_name("a{b}")
        && !is_valid_tag_name("AND") && !is_valid_tag_name("a\tb"), "names the search can't filter by are invalid");
    check(!is_valid_tag_name("a|b") && !is_valid_tag_name("a\"b") && !is_valid_tag_name("inbox:") && !is_valid_tag_name("Ext:psd")
        && !is_valid_tag_name("ext:") && is_valid_tag_name("inbox") && is_valid_tag_name("next:x") && is_valid_tag_name("a:b"),
        "names the query would read as OR, a phrase or a file term are invalid");
    check(normalize_tag_name("a|b\"c") == "a_b_c" && normalize_tag_name("inbox:").empty(), "normalize removes them");
    check(normalize_tag_name("  Holiday  Photos ") == "Holiday_Photos", "normalize turns spaces into _");
    check(normalize_tag_name("(2019)") == "2019" && normalize_tag_name("--x--") == "x", "normalize trims edges");
    check(normalize_tag_name("   ").empty() && normalize_tag_name("NOT").empty() && normalize_tag_name("{}").empty(),
        "normalize gives nothing for unusable text");
    check(is_valid_tag_name("A/B") && !is_valid_tag_name("A/") && !is_valid_tag_name("/A") && !is_valid_tag_name("A//B") &&
        !is_valid_tag_name("/"), "every level of a nested name needs a name");
    check(normalize_tag_name("A//B") == "A/B" && normalize_tag_name("/A/") == "A" && normalize_tag_name("//") == "" &&
        normalize_tag_name("Rock/ Live ") == "Rock/_Live", "normalize drops empty levels");

    for(int with_db = 0; with_db < 2; ++with_db)
    {
        const std::string label = with_db ? " (database)" : "";
        const std::filesystem::path db_path = dir / "core_test_tagging.db";
        remove_db(db_path);
        database db;
        library lib;
        if(with_db)
        {
            check(db.open(db_path) && open_library(lib, db), "open database for tagging: " + db.last_error());
        }
        fill(lib);
        file* a = lib.find_file("photos/a.jpg");
        file* b = lib.find_file("photos/b.png");
        file* c = lib.find_file("docs/c.txt");
        file* d = lib.find_file("d.bin");
        tag* image = lib.find_tag("image");
        tag* cat = lib.find_tag("cat");
        tag* dog = lib.find_tag("dog");

        // Renaming.
        tag* got = nullptr;
        check(lib.rename_tag(cat, "kitten", &got) == rename_result::Renamed && got == cat, "rename to a free name" + label);
        check(lib.find_tag("kitten") == cat && !lib.find_tag("cat") && a->tagged(cat), "rename updates lookup" + label);
        check(lib.rename_tag(cat, "kitten", &got) == rename_result::Unchanged && got == cat, "same name is unchanged" + label);
        check(lib.rename_tag(cat, "", &got) == rename_result::Invalid && !got, "empty name is invalid" + label);
        check(lib.rename_tag(cat, "two words") == rename_result::Invalid && cat->get_id() == "kitten", "name with space is invalid" + label);
        check(lib.rename_tag(nullptr, "x") == rename_result::Invalid, "no tag is invalid" + label);
        check(lib.rename_tag(cat, "Kitten") == rename_result::Renamed && cat->get_id() == "Kitten", "case-only change renames" + label);

        // Merge: dog -> IMAGE (case aside) keeps image's spelling and gets dog's files.
        lib.edit_file(c, dog, 1);
        check(lib.rename_tag(dog, "IMAGE", &got) == rename_result::Merged && got == image, "rename onto an existing tag merges" + label);
        check(image->get_id() == "image" && !lib.find_tag("dog"), "merged tag keeps the existing spelling, old one is gone" + label);
        check(paths(image->get_files()) == std::set<std::string>{"photos/a.jpg", "photos/b.png", "docs/c.txt"}, "merge takes the union" + label);
        check(c->get_tags().size() == 2, "merge leaves files with the target" + label);

        // Bulk edits.
        tag* t1 = lib.create_tag("t1");
        tag* t2 = lib.create_tag("t2");
        check(lib.edit_files({a, b, c, a, nullptr}, {t1, t2, t1}, true) == 6, "bulk add counts each new link once" + label);
        check(paths(lib.search("{t1}").files) == std::set<std::string>{"photos/a.jpg", "photos/b.png", "docs/c.txt"}, "bulk add shows in searches" + label);
        check(lib.edit_files({a, b}, {t1}, true) == 0, "bulk add of existing links changes nothing" + label);
        check(lib.edit_files({a, d}, {t2}, true) == 1 && d->tagged(t2), "bulk add skips files that have it" + label);
        check(lib.edit_files({a, b, d}, {t1, t2}, false) == 5 && !a->tagged(t1) && !d->tagged(t2), "bulk remove" + label);
        check(paths(lib.search("{t1}").files) == std::set<std::string>{"docs/c.txt"}, "bulk remove shows in searches" + label);
        check(lib.edit_files({}, {t1}, true) == 0, "bulk edit of nothing" + label);

        if(with_db)
        {
            check(db.last_error().empty(), "tagging writes without errors: " + db.last_error());
            // Reload: everything written, merge and rename included.
            library again;
            database db2;
            check(db2.open(db_path) && open_library(again, db2), "reload tagging database");
            check(again.find_tag("Kitten") && again.find_tag("Kitten")->get_files().size() == 1, "rename persisted");
            check(!again.find_tag("dog") && again.find_tag("image")->get_files().size() == 3, "merge persisted");
            check(paths(again.find_tag("t1")->get_files()) == std::set<std::string>{"docs/c.txt"}, "bulk edits persisted");
            again.attach(nullptr);
            db2.close();

            // A closed database fails bulk edits and renames without changing memory.
            db.close();
            check(lib.edit_files({a}, {t1}, true) == -1 && !a->tagged(t1), "bulk edit fails with the database" + label);
            check(lib.rename_tag(t2, "t3") == rename_result::Failed && t2->get_id() == "t2" && lib.find_tag("t2") == t2, "rename fails with the database");
            check(lib.rename_tag(t2, "T1") == rename_result::Failed && lib.find_tag("t2") == t2, "merge fails with the database");
            lib.attach(nullptr);
        }
        lib.attach(nullptr);
        db.close();
        remove_db(db_path);
    }

    // Inside the caller's transaction a bulk edit joins it; a failure undoes only the bulk edit.
    {
        const std::filesystem::path db_path = dir / "core_test_tagging2.db";
        remove_db(db_path);
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "open database for transaction test");
        fill(lib);
        check(db.begin(), "begin");
        check(lib.edit_files(lib.get_files(), {lib.retrieve_tag("all")}, true) == 4, "bulk edit inside a transaction");
        db.rollback();
        library again;
        database db2;
        check(db2.open(db_path) && open_library(again, db2), "reload after rollback");
        check(!again.find_tag("all") || again.find_tag("all")->get_files().empty(), "rolled back transaction takes the bulk edit with it");
        again.attach(nullptr);
        db2.close();
        lib.attach(nullptr);
        db.close(); // Windows can't delete a database that is still open
        remove_db(db_path);
    }

    // Folder names.
    namespace fs = std::filesystem;
    const std::string r = fs::absolute(dir / "Music Library").lexically_normal().u8string();
    auto in = [&](const std::string &rel) { return (fs::u8path(r) / fs::u8path(rel)).u8string(); };
    using names = std::vector<std::string>;
    check(folder_tags(r, in("a.mp3")) == names{"Music_Library"}, "a file in the root gets the root's name");
    check(folder_tags(r, in("Rock/Queen/a.mp3")) == (names{"Music_Library", "Rock", "Queen"}), "folders outermost first");
    check(folder_tags(r, in("rock/Rock/a.mp3")) == (names{"Music_Library", "rock"}), "repeated names appear once, case aside");
    check(folder_tags(r, in("(1)/--/a.mp3")) == (names{"Music_Library", "1"}), "unusable folder names are dropped");
    check(folder_tags(r, in("A/B/C/D/E/F/a.mp3"), 4) == (names{"Music_Library", "D", "E", "F"}), "deep nesting keeps the root and the nearest folders");
    check(folder_tags(r, in("A/a.mp3"), 1) == names{"Music_Library"}, "a limit of one keeps the root");
    check(folder_tags(r, (dir / "elsewhere" / "a.mp3").u8string()).empty(), "a file outside the root gets none");
    check(folder_tags(r + (r.back() == '/' || r.back() == '\\' ? "" : "/"), in("X/a.mp3")) == (names{"Music_Library", "X"}), "a trailing slash on the root is fine");
    check(folder_tags(fs::path(r).root_path().u8string(), (fs::path(r).root_path() / "Photos" / "a.jpg").u8string())
        == names{"Photos"}, "a drive root has no name");

    // Nested folder tags.
    check(folder_tag_path(r, in("a.mp3")) == "Music_Library", "a file in the root gets the root's name as its path");
    check(folder_tag_path(r, in("Rock/Queen/Disc 1/a.mp3")) == "Music_Library/Rock/Queen/Disc_1", "every folder, outermost first");
    check(folder_tag_path(r, in("Album/Album/a.mp3")) == "Music_Library/Album/Album", "a repeated name stays at each level");
    check(folder_tag_path(r, in("(1)/--/x/a.mp3")) == "Music_Library/1/x", "unusable folder names are left out of the path");
    check(folder_tag_path(r, (dir / "elsewhere" / "a.mp3").u8string()).empty(), "a file outside the root gets no path");
    check(folder_tag_path(fs::path(r).root_path().u8string(), (fs::path(r).root_path() / "Photos" / "2023" / "a.jpg").u8string())
        == "Photos/2023", "a drive root has no name in the path");
    check(is_valid_tag_name(folder_tag_path(r, in("A B/C{D}/a.mp3"))), "a folder path is a valid tag name");

    std::vector<scanned_file> scanned = {{in("Rock/a.mp3"), ""}, {in("Rock/b.mp3"), ""}, {in("rock/c.mp3"), ""}, {in("d.mp3"), ""},
        {in("Rock/CD2/e.mp3"), ""}};
    auto sug = suggest_folder_tags(r, scanned);
    check(sug.size() == 3 && sug[0].name == "Music_Library/Rock" && sug[0].files == (std::vector<std::size_t>{0, 1, 2}),
        "suggestions: one per folder, folders that differ in case together");
    check(sug.size() == 3 && sug[1].name == "Music_Library" && sug[1].files == std::vector<std::size_t>{3},
        "suggestions: files in the root get the root");
    check(sug.size() == 3 && sug[2].name == "Music_Library/Rock/CD2" && sug[2].files == std::vector<std::size_t>{4},
        "suggestions: a subfolder nests under its parent");
}

// Tags a file with one tag and nothing above it, the way a catalog made before parents were stored has it: the
// branch-edit tests below are about renaming and moving names, not about the parents edit_file adds.
static void tag_only(library &lib, file *f, const std::string &name)
{
    std::set<std::string> had;
    for(const tag *t : f->get_tags())
        had.insert(fold_case(t->get_id()));
    lib.edit_file(f, lib.retrieve_tag(name), 1);
    for(const std::string &level : tag_with_ancestors(name))
    {
        tag *t = lib.find_tag(level);
        if(fold_case(level) == fold_case(name) || had.count(fold_case(level)) || !t)
            continue;
        lib.edit_files({f}, {t}, false);
        if(t->get_files().empty())
            lib.delete_tag(t);
    }
}

// Nested tags: a slash nests a tag under another. Searching a parent finds its children; a branch renames whole.
static void nested_tags(const std::filesystem::path &dir)
{
    check(tag_parent("Music/Album/Disc_1") == "Music/Album" && tag_parent("Music").empty(), "tag_parent");
    check(tag_with_ancestors("A/B/C") == (std::vector<std::string>{"A/B/C", "A/B", "A"}) &&
        tag_with_ancestors("A") == std::vector<std::string>{"A"} && tag_with_ancestors("").empty(), "tag_with_ancestors");
    check(tag_under("music/album", "music") && tag_under("music", "music") && !tag_under("musical", "music") &&
        !tag_under("music", "music/album") && !tag_under("music", ""), "tag_under");

    {
        // A folder import tags a file with its whole chain, so either level can go and the other stays.
        library chain;
        file *f = chain.add_file("x.wtv");
        std::vector<tag*> levels;
        for(const std::string &level : tag_with_ancestors("FolderA/FolderB"))
            levels.push_back(chain.retrieve_tag(level));
        chain.edit_files({f}, levels, true);
        chain.delete_tag(chain.find_tag("FolderA/FolderB"));
        check(f->get_tags().size() == 1 && f->get_tags()[0]->get_id() == "FolderA", "deleting FolderB keeps FolderA");
    }

    library lib;
    file *a = lib.add_file("a.flac"), *b = lib.add_file("b.flac"), *c = lib.add_file("c.flac"), *d = lib.add_file("d.flac");
    tag_only(lib, a, "NGE/Rebuild/2.0/Disc_1");
    tag_only(lib, b, "NGE/Rebuild/3.0");
    tag_only(lib, c, "NGE/Show/Disc_1");
    tag_only(lib, d, "NGE_Live");
    tag_only(lib, d, "favorites");
    check(paths(lib.search("{nge}").files) == std::set<std::string>{"a.flac", "b.flac", "c.flac"}, "a parent finds every file under it");
    check(paths(lib.search("{NGE/Rebuild}").files) == std::set<std::string>{"a.flac", "b.flac"}, "a branch finds its own files only");
    check(paths(lib.search("{NGE/Rebuild/2.0/Disc_1}").files) == std::set<std::string>{"a.flac"}, "a leaf finds itself");
    check(paths(lib.search("{NGE -NGE/Rebuild}").files) == std::set<std::string>{"c.flac"}, "excluding a branch");
    check(paths(lib.search("{NGE/Rebuild OR favorites}").files) == std::set<std::string>{"a.flac", "b.flac", "d.flac"}, "a branch in OR");
    check(lib.search("{NGE/Rebuild/2}").files.empty(), "a branch is matched by whole levels, not by prefix");
    check(paths(lib.search("disc_1").files) == std::set<std::string>{"a.flac", "c.flac"}, "plain words see nested tag names");

    check(lib.rename_branch("NGE/Rebuild", "NGE/Rebuild/X") == -1, "a branch can't move under itself");
    check(lib.rename_branch("NGE/Rebuild", "bad name") == -1, "a branch can't get an invalid name");
    check(lib.rename_branch("Nothing", "Else") == 0, "renaming an empty branch changes nothing");
    check(lib.rename_branch("nge/rebuild", "NGE/Rebuild_of_Evangelion") == 2, "a branch renames every tag under it, case aside");
    check(lib.find_tag("NGE/Rebuild_of_Evangelion/2.0/Disc_1") && lib.find_tag("NGE/Rebuild_of_Evangelion/3.0") &&
        !lib.find_tag("NGE/Rebuild/3.0"), "renamed names");
    check(lib.find_tag("NGE_Live") && lib.find_tag("NGE/Show/Disc_1"), "tags outside the branch stay");
    check(lib.rename_branch("NGE/Show", "NGE/Rebuild_of_Evangelion/2.0") == 1, "a branch merges into an existing one");
    tag *disc = lib.find_tag("NGE/Rebuild_of_Evangelion/2.0/Disc_1");
    check(disc && paths(disc->get_files()) == std::set<std::string>{"a.flac", "c.flac"} && !lib.find_tag("NGE/Show/Disc_1"),
        "merged children share the tag");
    check(lib.rename_branch("nge", "NGE") == 0, "a branch renamed to the same spelling changes nothing");

    // Deleting a tag but keeping what is under it: the children move up to its parent.
    {
        library keep;
        file *k1 = keep.add_file("k1.flac"), *k2 = keep.add_file("k2.flac"), *k3 = keep.add_file("k3.flac");
        tag_only(keep, k1, "Music");
        tag_only(keep, k1, "Music/Rock");
        tag_only(keep, k2, "Music/Rock/Live");
        tag_only(keep, k3, "Music/Pop");
        tag_only(keep, k3, "Pop");
        std::vector<library::tag_move> moves;
        check(keep.delete_tag_keep_children("Nothing") == 0 && keep.delete_tag_keep_children("") == -1, "keep-children on nothing");
        check(keep.delete_tag_keep_children("music", &moves) == 3, "a top-level tag's children move to the top");
        check(!keep.find_tag("Music") && keep.find_tag("Rock") && keep.find_tag("Rock/Live") && keep.find_tag("Pop") &&
            !keep.find_tag("Music/Pop"), "children moved up, the tag is gone");
        check(paths(keep.find_tag("Pop")->get_files()) == std::set<std::string>{"k3.flac"} &&
            tag_names(k1) == std::set<std::string>{"Rock"}, "a moved name merges, files keep their other tags");
        check(moves.size() == 2 && moves[0].first == "Music/Rock" && moves[0].second == "Rock", "moves list the direct children");
        tag_only(keep, k1, "Rock/Acoustic/Intro");
        check(keep.delete_tag_keep_children("Rock/Acoustic") == 1 && keep.find_tag("Rock/Intro") &&
            !keep.find_tag("Rock/Acoustic/Intro"), "a virtual parent: children move to its parent");

        // A child with the deleted tag's own name keeps its files: it becomes a fresh tag, not a merge into the one that goes.
        file *k4 = keep.add_file("k4.flac"), *k5 = keep.add_file("k5.flac");
        tag_only(keep, k4, "Same");
        tag_only(keep, k4, "Same/Same");
        tag_only(keep, k5, "Same/Same");
        check(keep.delete_tag_keep_children("Same") == 1 && keep.find_tag("Same") && !keep.find_tag("Same/Same") &&
            paths(keep.find_tag("Same")->get_files()) == std::set<std::string>{"k4.flac", "k5.flac"}, "a child named like its parent keeps its files");

        // That child's own children land on its siblings' old names ("X/X/Y" on "X/Y"), so they move only once the
        // siblings have: the two stay apart instead of merging.
        file *k6 = keep.add_file("k6.flac"), *k7 = keep.add_file("k7.flac"), *k8 = keep.add_file("k8.flac");
        tag_only(keep, k6, "X");
        tag_only(keep, k6, "X/X");
        tag_only(keep, k7, "X/X/Y");
        tag_only(keep, k8, "X/Y");
        check(keep.delete_tag_keep_children("X", &moves) == 3 && tag_names(k6) == std::set<std::string>{"X"} &&
            tag_names(k7) == std::set<std::string>{"X/Y"} && tag_names(k8) == std::set<std::string>{"Y"},
            "a child named like its parent moves after its siblings");
        check(moves.size() == 2 && moves[0].first == "X/Y" && moves[1].first == "X/X", "moves list that child last");

        // Children whose names differ in case are one child, and merge into a tag of that name elsewhere.
        file *k9 = keep.add_file("k9.flac"), *k10 = keep.add_file("k10.flac"), *k11 = keep.add_file("k11.flac");
        tag_only(keep, k9, "Genre/jazz");
        tag_only(keep, k10, "Genre/Jazz/Live");
        tag_only(keep, k11, "JAZZ");
        check(keep.delete_tag_keep_children("Genre") == 2 && tag_names(k9) == std::set<std::string>{"JAZZ"} &&
            keep.find_tag("jazz/live") && tag_names(k10) == std::set<std::string>{keep.find_tag("jazz/live")->get_id()} &&
            keep.find_tag("JAZZ")->get_files().size() == 2, "children that differ in case move together and merge, case aside");

        // A folder import tags a file with the whole chain; deleting a middle level keeps the rest, moved up.
        file *k12 = keep.add_file("k12.flac");
        std::vector<tag*> chain;
        for(const std::string &level : tag_with_ancestors("A/B/C/D"))
            chain.push_back(keep.retrieve_tag(level));
        keep.edit_files({k12}, chain, true);
        check(keep.delete_tag_keep_children("A/B") == 2 && tag_names(k12) == std::set<std::string>{"A", "A/C", "A/C/D"},
            "deleting a middle level moves the chain below it up");
        check(keep.delete_tag_keep_children("A") == 2 && tag_names(k12) == std::set<std::string>{"C", "C/D"},
            "then deleting the top level");
    }

    // Renaming a branch into its own parent: a grandchild named like the branch takes the branch's old name once it is
    // free, instead of merging into it.
    {
        library up;
        file *u1 = up.add_file("u1.flac"), *u2 = up.add_file("u2.flac");
        tag_only(up, u1, "A/B");
        tag_only(up, u2, "A/B");
        tag_only(up, u2, "A/B/B");
        check(up.rename_branch("A/B", "A") == 2 && tag_names(u1) == std::set<std::string>{"A"} &&
            tag_names(u2) == std::set<std::string>{"A", "A/B"}, "a branch renamed into its parent keeps a same-name grandchild apart");
        check(up.rename_branch("A", "A/B") == -1 && up.rename_branch("a", "A/b/c") == -1, "a branch can't move under itself, case aside");
    }

    const std::filesystem::path db_path = dir / "core_test_nested.db";
    remove_db(db_path);
    {
        database db;
        library saved;
        check(db.open(db_path) && open_library(saved, db), "set up nested tag database: " + db.last_error());
        tag_only(saved, saved.add_file("x.flac"), "Music/Old/CD1");
        tag_only(saved, saved.add_file("y.flac"), "Music/Old");
        saved.retrieve_tag("Music/New");
        check(saved.rename_branch("Music/Old", "Music/New") == 2 && db.last_error().empty(), "rename a branch in the database");
        // Keeping children inside the caller's transaction, as the GUI does it.
        file *z = saved.add_file("z.flac");
        tag_only(saved, z, "Film");
        tag_only(saved, z, "Film/Noir");
        tag_only(saved, saved.add_file("w.flac"), "Noir");
        check(db.begin() && saved.delete_tag_keep_children("Film") == 1 && db.commit() && db.last_error().empty(),
            "keep children in the database");
        saved.attach(nullptr);
    }
    {
        database db;
        library loaded;
        check(db.open(db_path) && open_library(loaded, db), "reload nested tags: " + db.last_error());
        tag *n = loaded.find_tag("Music/New"), *cd = loaded.find_tag("Music/New/CD1");
        check(n && cd && paths(n->get_files()) == std::set<std::string>{"y.flac"} && paths(cd->get_files()) == std::set<std::string>{"x.flac"}
            && !loaded.find_tag("Music/Old") && !loaded.find_tag("Music/Old/CD1"), "a renamed branch is saved");
        tag *noir = loaded.find_tag("Noir");
        check(noir && !loaded.find_tag("Film") && !loaded.find_tag("Film/Noir") &&
            paths(noir->get_files()) == std::set<std::string>{"z.flac", "w.flac"} && loaded.find_file("z.flac")->get_tags().size() == 1,
            "kept children are saved, merged into the tag they landed on");
        loaded.attach(nullptr);
    }
    remove_db(db_path);
}

// Every file's tags and every tag, as text, to compare a library before and after a change and its undo.
static std::string tag_state(const library &lib)
{
    std::set<std::string> lines;
    for(const file *f : lib.get_files())
    {
        std::string line = f->get_path() + ":";
        for(const std::string &name : tag_names(f))
            line += " " + name;
        lines.insert(line);
    }
    for(const tag *t : lib.get_tags())
        lines.insert("tag " + t->get_id());
    std::string out;
    for(const std::string &line : lines)
        out += line + "\n";
    return out;
}

// The tag model: a file in a nested tag is in every level above it; a level can be taken out of one file; every
// operation reports what it did so it can be taken back and made again.
static void tag_model(const std::filesystem::path &dir)
{
    // Adding a tag adds the levels above it, however it is added.
    {
        library lib;
        file *a = lib.add_file("a.flac"), *b = lib.add_file("b.flac");
        check(lib.edit_file(a, lib.retrieve_tag("Music/Rock"), 1) && tag_names(a) == std::set<std::string>{"Music", "Music/Rock"},
            "hand tagging a nested tag adds its parent");
        check(lib.find_tag("Music") && lib.search("{Music}").files.size() == 1, "the parent is a real tag");
        check(lib.edit_files({a, b}, {lib.retrieve_tag("Music/Rock/Live")}, true) == 4 &&
            tag_names(b) == std::set<std::string>{"Music", "Music/Rock", "Music/Rock/Live"},
            "bulk add counts the levels it linked");
        check(lib.edit_files({a}, {lib.find_tag("Music/Rock")}, false) == 1 && tag_names(a) ==
            std::set<std::string>{"Music", "Music/Rock/Live"}, "removing a tag takes off only that tag");
        check(lib.tag_files({a, b}, {"Film/Noir", "x"}) == 6 && tag_names(a).count("Film") && tag_names(b).count("x") &&
            lib.tag_files({a}, {"bad name"}) == -1 && lib.tag_files({}, {"Nothing/Made"}) == 0 && !lib.find_tag("Nothing"),
            "tag_files makes tags and their parents, refuses bad names, makes nothing for no file");
        check(lib.tag_files({a, b}, {"Film/Noir"}) == 0 && lib.get_tags().size() == 6, "adding what is there changes nothing");
        check(lib.tag_files({a}, {"Good_one", "bad name"}) == -1 && !lib.find_tag("Good_one") && lib.get_tags().size() == 6,
            "a bad name later in the list leaves no tag behind");
    }

    // An add reports the links and the tags it made; taking it back and making it again restores each state.
    {
        library lib;
        file *a = lib.add_file("a.flac"), *b = lib.add_file("b.flac");
        lib.tag_files({a}, {"Music"});
        const std::string before = tag_state(lib);
        tag_change c;
        check(lib.tag_files({a, b}, {"Music/Rock"}, &c) == 3, "tag the files");
        check(c.added.size() == 3 && c.removed.empty() && c.created == std::vector<std::string>{"Music/Rock"} && c.deleted.empty(),
            "the record lists only links and tags that were new");
        const std::string after = tag_state(lib);
        check(lib.apply_tag_change(c, true) == 3 && tag_state(lib) == before, "undo puts the tags back as they were");
        check(lib.apply_tag_change(c, false) == 3 && tag_state(lib) == after, "redo makes the change again");
    }

    // The branch operations: each undone and redone, in memory and in a database.
    for(int use_db = 0; use_db < 2; use_db++)
    {
        const std::string label = use_db ? " (database)" : "";
        const std::filesystem::path db_path = dir / "core_test_tag_model.db";
        remove_db(db_path);
        database db;
        library lib;
        if(use_db)
            check(db.open(db_path) && open_library(lib, db), "open the database" + label + ": " + db.last_error());
        file *f1 = lib.add_file("1.flac"), *f2 = lib.add_file("2.flac"), *f3 = lib.add_file("3.flac"), *f4 = lib.add_file("4.flac");
        lib.tag_files({f1}, {"Music/Rock/Live", "Pop"});
        lib.tag_files({f2}, {"Music/Rock"});
        lib.tag_files({f3}, {"Music/Pop", "Pop", "Same/Same"});
        lib.tag_files({f4}, {"Same", "Music/Rock/Acoustic"});
        lib.create_tag("Empty");

        auto roundtrip = [&](const std::string &what, auto change)
        {
            const std::string before = tag_state(lib);
            tag_change c;
            change(&c);
            const std::string after = tag_state(lib);
            check(before != after && !c.empty(), what + " changes something" + label);
            check(lib.apply_tag_change(c, true) >= 0 && tag_state(lib) == before, what + ": undo" + label);
            check(lib.apply_tag_change(c, false) >= 0 && tag_state(lib) == after, what + ": redo" + label);
            check(lib.apply_tag_change(c, true) >= 0 && tag_state(lib) == before, what + ": undo again" + label);
            check(lib.apply_tag_change(c, false) >= 0 && tag_state(lib) == after, what + ": redo again" + label);
            if(use_db)
            {
                database again;
                library loaded;
                check(again.open(db_path) && open_library(loaded, again) && tag_state(loaded) == after,
                    what + ": the database holds the redone state" + label + ": " + again.last_error());
                loaded.attach(nullptr);
            }
        };

        roundtrip("rename a tag", [&](tag_change *c) { lib.rename_tag(lib.find_tag("Music/Pop"), "Music/Jazz", nullptr, c); });
        roundtrip("rename an empty tag", [&](tag_change *c) { lib.rename_tag(lib.find_tag("Empty"), "Void", nullptr, c); });
        roundtrip("merge a tag", [&](tag_change *c) { lib.rename_tag(lib.find_tag("Music/Jazz"), "pop", nullptr, c); });
        roundtrip("rename a branch", [&](tag_change *c) { lib.rename_branch("Music/Rock", "Music/Metal", c); });
        roundtrip("merge a branch", [&](tag_change *c) { lib.rename_branch("Music/Metal/Live", "Music/Metal/Acoustic", c); });
        roundtrip("delete a tag", [&](tag_change *c) { lib.delete_tag(lib.find_tag("Music"), c); });
        roundtrip("delete a tag and keep its children", [&](tag_change *c) { lib.delete_tag_keep_children("Music/Metal", nullptr, c); });
        roundtrip("delete a tag and keep a child named like it", [&](tag_change *c) { lib.delete_tag_keep_children("Same", nullptr, c); });
        roundtrip("take a tag off files", [&](tag_change *c) { lib.edit_files({f1, f3}, {lib.find_tag("Pop")}, false, c); });
        roundtrip("take a level out of a file", [&](tag_change *c) { lib.remove_level({f1}, "Acoustic", nullptr, c); });
        if(use_db)
        {
            check(db.last_error().empty(), "no write failed" + label + ": " + db.last_error());
            lib.attach(nullptr);
            db.close();
        }
        remove_db(db_path);
    }

    // Taking a level out of one file (the design's table).
    {
        library lib;
        file *f = lib.add_file("f.flac"), *g = lib.add_file("g.flac");
        lib.tag_files({f, g}, {"A/B/C"});
        std::vector<std::string> joined;
        tag_change c;
        check(lib.remove_level({f}, "B", &joined, &c) == 1 && tag_names(f) == std::set<std::string>{"A", "A/C"} &&
            tag_names(g) == std::set<std::string>{"A", "A/B", "A/B/C"} && joined.empty(),
            "a middle level goes from one file, the rest moves up, other files keep theirs");
        check(c.created == std::vector<std::string>{"A/C"} && c.removed.size() == 2 && c.added.size() == 1, "the record of that");
        check(lib.remove_level({f}, "b", &joined) == 0, "a level the file doesn't have changes nothing");
        check(lib.remove_level({f}, "A", &joined) == 1 && tag_names(f) == std::set<std::string>{"C"} && !lib.find_tag("A/C") &&
            lib.find_tag("A") && lib.find_tag("A")->get_files().size() == 1, "the top level goes: its children become top level");
        check(lib.remove_level({g}, "C", &joined) == 1 && tag_names(g) == std::set<std::string>{"A", "A/B"} &&
            !lib.find_tag("A/B/C"), "a leaf goes alone, the file stays in the levels above it");
        check(lib.remove_level({g}, "A/B", &joined) == -1 && lib.remove_level({g}, "bad name", &joined) == -1 &&
            lib.remove_level({g}, "", &joined) == -1, "a level is one valid name");
        check(lib.remove_level({nullptr, g, g}, "A", &joined) == 1 && tag_names(g) == std::set<std::string>{"B"},
            "repeats and nullptr are skipped");
    }
    {
        // Joining a tag that is there is said; making one isn't. Tags no file has any more are deleted.
        library lib;
        file *f = lib.add_file("f.flac"), *g = lib.add_file("g.flac"), *h = lib.add_file("h.flac");
        lib.tag_files({f}, {"NGE/Disc1"});
        lib.tag_files({g}, {"Disc1"});
        lib.tag_files({h}, {"NGE/Disc2"});
        std::vector<std::string> joined;
        check(lib.remove_level({f, h}, "nge", &joined) == 2 && joined == std::vector<std::string>{"Disc1"} &&
            tag_names(f) == std::set<std::string>{"Disc1"} && tag_names(h) == std::set<std::string>{"Disc2"} &&
            lib.find_tag("Disc1")->get_files().size() == 2 && !lib.find_tag("NGE") && !lib.find_tag("NGE/Disc1"),
            "the file joins the tag that exists; the new one is made without a notice; the old ones are deleted");
    }
    {
        // One name more than once on a file: a chip is a name, taking it out drops every level of that name.
        library lib;
        file *duet = lib.add_file("duet.flac"), *self = lib.add_file("self.flac"), *twice = lib.add_file("twice.flac");
        lib.tag_files({duet}, {"Queen/Live", "Metallica/Live"});
        check(lib.remove_level({duet}, "Live") == 1 && tag_names(duet) == std::set<std::string>{"Queen", "Metallica"},
            "a name on two paths goes from both");
        lib.tag_files({duet}, {"Queen/Live", "Metallica/Live"});
        check(lib.remove_level({duet}, "Queen") == 1 &&
            tag_names(duet) == std::set<std::string>{"Metallica", "Metallica/Live", "Live"}, "the other path keeps its own");
        lib.tag_files({self}, {"Rock/Rock"});
        check(lib.remove_level({self}, "Rock") == 1 && tag_names(self).empty() && !lib.find_tag("Rock/Rock"),
            "a path with nothing left only goes");
        lib.tag_files({twice}, {"Artist/Artist/Live"});
        check(lib.remove_level({twice}, "Artist") == 1 && tag_names(twice) == std::set<std::string>{"Live"},
            "a level named like its parent goes too");
    }
}

// Watched folders: stored in the database, rescans add what is new (not temporary or removed files) and relink
// moved files by identity.
static void watched_folders(const std::filesystem::path &dir)
{
    namespace fs = std::filesystem;
    check(temporary_file("a/b/movie.mp4.crdownload") && temporary_file("x/~$report.docx") && temporary_file("x/.~lock.a.odt#") &&
        temporary_file("x/A.TMP") && temporary_file("x/song.part"), "temporary_file knows downloads, temp and lock files");
    check(!temporary_file("x/part") && !temporary_file("x/photo.jpg") && !temporary_file("x/.tmp") && !temporary_file("x/temp/a.txt"),
        "temporary_file leaves other files alone");

    const fs::path root = dir / "core_test_watch";
    fs::remove_all(root);
    touch(root / "a.txt", "a");
    touch(root / "sub" / "b.txt", "b");
    const fs::path db_path = dir / "core_test_watch.db";
    remove_db(db_path);
    const std::string root_s = root.u8string();
    auto known_paths = [](const library &lib)
    {
        std::unordered_set<std::string> known;
        for(const file* f : lib.get_files())
            known.insert(f->get_path());
        return known;
    };
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "open database for watched folders: " + db.last_error());
        check(lib.add_files(scan_folder(root_s).files) == 2, "import the folder to watch");
        check(lib.watch_folder(root_s + "/") && lib.watched_folders() == std::vector<std::string>{root_s},
            "watch_folder keeps the folder without a trailing separator");
        check(lib.watch_folder((root / "sub").u8string()) && lib.watched_folders().size() == 1, "a folder under a watched one is covered");
        check(lib.is_watched((root / "sub" / "b.txt").u8string()) && !lib.is_watched((dir / "elsewhere.txt").u8string()),
            "is_watched tells what is under a watched folder");

        touch(root / "c.txt", "c");
        touch(root / "c.tmp", "t");
        touch(root / "sub" / "d.jpg.crdownload", "d");
        std::unordered_set<std::string> known = known_paths(lib);
        folder_scan scan = scan_folder(root_s, nullptr, nullptr, &known);
        check(scan.files.size() == 3, "scan_folder leaves known files out");
        watch_sync sync = lib.sync_watched(scan.files);
        check(!sync.failed && sync.added.size() == 1 && sync.added[0]->get_path() == (root / "c.txt").u8string() &&
            sync.relinked.empty(), "sync_watched adds the new file, not temporary ones");
        check(lib.sync_watched(scan_folder(root_s).files).added.empty(), "a second sync adds nothing");

        check(lib.remove_file(lib.find_file((root / "c.txt").u8string())), "remove a watched file");
        check(lib.sync_watched(scan_folder(root_s).files).added.empty(), "a file removed from a watched folder isn't added back");

        file* b = lib.find_file((root / "sub" / "b.txt").u8string());
        lib.edit_file(b, lib.retrieve_tag("bee"), true);
        fs::create_directories(root / "sub2");
        fs::rename(root / "sub" / "b.txt", root / "sub2" / "b2.txt");
        sync = lib.sync_watched(scan_folder(root_s, nullptr, nullptr, &known).files);
        file* moved = lib.find_file((root / "sub2" / "b2.txt").u8string());
        check(!sync.failed && sync.relinked.size() == 1 && sync.added.empty() && moved == b &&
            sync.relinked_from == std::vector<std::string>{(root / "sub" / "b.txt").u8string()} && tag_names(moved) == std::set<std::string>{"bee"},
            "a missing file found by identity is relinked with its tags");
        check(db.last_error().empty(), "watched folder writes without errors: " + db.last_error());
        lib.attach(nullptr);
    }
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "reopen database for watched folders: " + db.last_error());
        check(lib.watched_folders() == std::vector<std::string>{root_s}, "watched folders are saved");
        check(lib.find_file((root / "sub2" / "b2.txt").u8string()) && !lib.find_file((root / "sub" / "b.txt").u8string()),
            "a relink by a sync is saved");
        check(lib.sync_watched(scan_folder(root_s).files).added.empty(), "a removed file stays out after a reopen");
        check(lib.ignore_file((root / "c.txt").u8string(), "another:file") &&
            lib.sync_watched(scan_folder(root_s).files).added.size() == 1, "a file of another identity at an ignored path is added");
        lib.remove_file(lib.find_file((root / "c.txt").u8string()));
        const std::string c_path = (root / "c.txt").u8string();
        check(lib.add_files({{c_path, file_identity(c_path)}}) == 1 && lib.remove_file(lib.find_file((root / "c.txt").u8string())),
            "adding a removed file by hand brings it back");
        std::vector<file_snapshot> snaps = lib.snapshot_files({lib.find_file((root / "a.txt").u8string())});
        lib.remove_files({lib.find_file((root / "a.txt").u8string())});
        check(lib.restore_files(snaps) == 1, "restore a removed watched file");

        check(lib.watch_folder((root / "sub2").u8string()) && lib.unwatch_folder(root_s + "/") && lib.watched_folders().empty(),
            "unwatch_folder stops watching");
        check(lib.watch_folder((root / "sub2").u8string()) && lib.watch_folder(root_s) && lib.watched_folders() == std::vector<std::string>{root_s},
            "a folder above a watched one takes its place");
        check(lib.unwatch_folder(root_s) && !lib.unwatch_folder(root_s), "a folder no longer watched can't be unwatched");
        check(lib.find_file((root / "a.txt").u8string()) && lib.get_files().size() == 2, "unwatching keeps the files");
        lib.attach(nullptr);
    }
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db) && lib.watched_folders().empty(), "unwatching is saved");
        check(lib.watch_folder(root_s) && lib.sync_watched(scan_folder(root_s).files).added.empty(),
            "a sync after reopening adds nothing new");
        db.close();
        check(!lib.watch_folder((dir / "other").u8string()) && lib.watched_folders().size() == 1, "a failed watch_folder changes nothing");
        check(!lib.unwatch_folder(root_s) && lib.watched_folders().size() == 1, "a failed unwatch_folder changes nothing");
        touch(root / "e.txt", "e");
        watch_sync failed = lib.sync_watched(scan_folder(root_s).files);
        check(failed.failed && !lib.find_file((root / "e.txt").u8string()), "a failed sync_watched changes nothing");
        lib.attach(nullptr);
    }
    remove_db(db_path);
    fs::remove_all(root);
}


static std::string read_all(const std::filesystem::path &file);

static void audio_tag_storage(const std::filesystem::path &dir)
{
    const std::filesystem::path db_path = dir / "core_test_audio.db";
    remove_db(db_path);
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "open database for audio tags: " + db.last_error());
        file* a = lib.add_file("/music/a.flac");
        file* b = lib.add_file("/music/b.mp3");
        check(a && b && !a->get_audio(), "a file has no audio tags until they are read");
        audio_tags song;
        song.title = "Cruel Angel's Thesis";
        song.artist = "Yoko Takahashi";
        song.album = "Neon Genesis";
        check(lib.set_audio_tags(a, song), "set_audio_tags stores the tags: " + db.last_error());
        check(lib.set_audio_tags(b, audio_tags()), "a file with no tags is recorded too");
        song.title = "Renamed";
        check(lib.set_audio_tags(a, song) && a->get_audio() && a->get_audio()->title == "Renamed", "set_audio_tags replaces the old record");
        check(!lib.set_audio_tags(nullptr, song), "audio tags of nullptr are refused");
        std::vector<file_snapshot> snap = lib.snapshot_files({ a });
        check(lib.remove_file(a), "remove the file with tags");
        check(lib.restore_files(snap) == 1 && lib.find_file("/music/a.flac") && lib.find_file("/music/a.flac")->get_audio() &&
            lib.find_file("/music/a.flac")->get_audio()->artist == "Yoko Takahashi", "restoring a removed file brings its audio tags back");
    }
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "reopen database for audio tags: " + db.last_error());
        file* a = lib.find_file("/music/a.flac");
        file* b = lib.find_file("/music/b.mp3");
        check(a && a->get_audio() && a->get_audio()->title == "Renamed" && a->get_audio()->album == "Neon Genesis",
            "audio tags survive a reload");
        check(b && b->get_audio() && b->get_audio()->title.empty(), "an empty record survives a reload (the file is not read again)");
        check(lib.remove_file(b), "remove a file with an audio record");
    }
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db) && !lib.find_file("/music/b.mp3"), "removed file stays removed");
    }

    // The genre is stored with the rest. A row an older build wrote has none (NULL): it loads, marked to be read again.
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "open database for genres: " + db.last_error());
        file* c = lib.add_file("/music/c.ogg");
        audio_tags song;
        song.title = "Calm";
        song.genre = "Ambient; Downtempo";
        check(c && lib.set_audio_tags(c, song), "store a song with a genre: " + db.last_error());
    }
    {
        sqlite3 *h = nullptr;
        sqlite3_open(db_path.u8string().c_str(), &h);
        check(sqlite3_exec(h, "UPDATE audio_tags SET genre = NULL WHERE title = 'Renamed';", nullptr, nullptr, nullptr) == SQLITE_OK,
            "clear a genre the way an older build leaves it");
        sqlite3_close(h);
    }
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "reopen database for genres: " + db.last_error());
        const file* a = lib.find_file("/music/a.flac");
        const file* c = lib.find_file("/music/c.ogg");
        check(c && c->get_audio() && c->get_audio()->genre == "Ambient; Downtempo" && !c->get_audio()->outdated,
            "the genre survives a reload");
        check(a && a->get_audio() && a->get_audio()->title == "Renamed" && a->get_audio()->outdated,
            "a record with no genre keeps its tags and is marked to be read again");
    }

    // Read only: the catalog loads, nothing is written, and a file that isn't there is not made.
    {
        auto stamp = [&](const std::filesystem::path &p) {
            std::error_code ec;
            auto size = std::filesystem::file_size(p, ec);
            return std::to_string(ec ? 0 : size) + "/" + std::to_string(std::filesystem::last_write_time(p, ec).time_since_epoch().count());
        };
        std::string before = stamp(db_path);
        database db;
        library lib;
        check(db.open_read_only(db_path) && db.load(lib), "open a catalog read only: " + db.last_error());
        const file* c = lib.find_file("/music/c.ogg");
        check(c && c->get_audio() && c->get_audio()->genre == "Ambient; Downtempo", "read only: the songs load");
        db.close();
        check(stamp(db_path) == before, "read only: the catalog file is unchanged");
        database missing;
        check(!missing.open_read_only(dir / "core_test_no_such.db") && !std::filesystem::exists(dir / "core_test_no_such.db"),
            "read only: a missing catalog is not created");
    }
    // Read only, a catalog from before the genre and the board frame columns still loads (it can't be given them).
    {
        sqlite3 *h = nullptr;
        sqlite3_open(db_path.u8string().c_str(), &h);
        check(sqlite3_exec(h, "ALTER TABLE audio_tags DROP COLUMN genre; ALTER TABLE board_item DROP COLUMN frame;",
            nullptr, nullptr, nullptr) == SQLITE_OK, "make a catalog from before genres and board frames");
        sqlite3_close(h);
        database db;
        library lib;
        check(db.open_read_only(db_path) && db.load(lib), "read only: an older catalog loads: " + db.last_error());
        const file* c = lib.find_file("/music/c.ogg");
        check(c && c->get_audio() && c->get_audio()->title == "Calm" && c->get_audio()->outdated,
            "read only: an older catalog's songs load, marked to be read again");
    }

    // The music list for other programs.
    {
        const std::filesystem::path json = dir / "core_test_music.json";
        std::vector<music_entry> songs(2);
        songs[0].path = "E:\\Music\\Muse\\01 Take a Bow.flac";
        songs[0].tags.title = "Take a \"Bow\"";
        songs[0].tags.artist = "Muse";
        songs[0].tags.genre = "Rock";
        songs[0].tags_of_file = { "music/muse", "calm" };
        songs[1].path = "/music/no tags.mp3";
        std::string error;
        check(export_music(songs, json, error), "export music: " + error);
        std::string text = read_all(json);
        check(text == "[\n"
            "  {\"path\": \"E:\\\\Music\\\\Muse\\\\01 Take a Bow.flac\", \"title\": \"Take a \\\"Bow\\\"\", \"artist\": \"Muse\", "
            "\"album\": \"\", \"genre\": \"Rock\", \"tags\": [\"music/muse\", \"calm\"]},\n"
            "  {\"path\": \"/music/no tags.mp3\", \"title\": \"no tags\", \"artist\": \"\", \"album\": \"\", \"genre\": \"\", \"tags\": []}\n"
            "]\n", "music list JSON: " + text);
        check(export_music({}, json, error) && read_all(json) == "[]\n", "an empty music list is an empty array");
        std::filesystem::remove(json);
    }
    remove_db(db_path);
}

static std::string read_all(const std::filesystem::path &file)
{
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

static void boards(const std::filesystem::path &dir)
{
    namespace fs = std::filesystem;
    const fs::path db_path = dir / "core_test_boards.db";
    const fs::path pics = dir / "boards-pics";
    fs::remove_all(pics);
    fs::create_directories(pics);
    touch(pics / "a.png", "a");
    touch(pics / "b.png", "b");
    touch(pics / "c.png", "c");
    remove_db(db_path);
    std::int64_t id_a = 0, id_b = 0, id_c = 0, board_id = 0;
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "boards: open: " + db.last_error());
        check(lib.get_boards().empty(), "boards: a new library has none");
        file* a = lib.add_file((pics / "a.png").u8string());
        file* b = lib.add_file((pics / "b.png").u8string());
        file* c = lib.add_file((pics / "c.png").u8string());
        id_a = a->get_db_id();
        id_b = b->get_db_id();
        id_c = c->get_db_id();
        board* bd = lib.add_board("Spring \xC3\xA7", "motif/fang -source/chrome");
        check(bd && bd->get_db_id() > 0 && bd->get_name() == "Spring \xC3\xA7", "boards: add");
        board_id = bd->get_db_id();
        check(lib.get_boards().size() == 1 && lib.find_board(board_id) == bd, "boards: listed and found");
        check(lib.place_on_board(bd, {{id_a, 10.5, -20.25, 1.0, 0}, {id_b, 300, 40, 2.5, 1}}), "boards: place");
        check(bd->get_items().size() == 2 && bd->find_item(id_b) && bd->find_item(id_b)->scale == 2.5, "boards: items kept");
        check(lib.place_on_board(bd, {{id_a, 99, 98, 0.5, 7}}), "boards: moving a placed file");
        check(bd->find_item(id_a)->frame < 0, "boards: no paused frame by default");
        board_item framed = *bd->find_item(id_a);
        framed.frame = 12.5;
        check(lib.place_on_board(bd, {framed}) && bd->find_item(id_a)->frame == 12.5, "boards: a paused frame is kept");
        board_item moved = *bd->find_item(id_a);
        moved.x = 5;
        check(lib.place_on_board(bd, {moved}) && bd->find_item(id_a)->frame == 12.5 && bd->find_item(id_a)->x == 5,
            "boards: re-placing the stored item keeps its frame");
        moved.x = 99;
        check(lib.place_on_board(bd, {moved}), "boards: put back");
        check(bd->get_items().size() == 2 && bd->find_item(id_a)->x == 99 && bd->find_item(id_a)->z == 7,
            "boards: a move replaces, not adds");
        check(!lib.place_on_board(bd, {{id_c, 0, 0, 0.0, 0}}), "boards: a zero scale is refused");
        check(!lib.place_on_board(bd, {{987654, 0, 0, 1.0, 0}}), "boards: an unknown file is refused");
        check(bd->get_items().size() == 2, "boards: a refused batch changes nothing");
        check(lib.set_board_query(bd, "ext:png"), "boards: query");
        check(lib.rename_board(bd, "Autumn"), "boards: rename");
        check(!lib.place_on_board(nullptr, {}) && !lib.rename_board(nullptr, "x"), "boards: nullptr refused");
    }
    {
        // A catalog from before the column existed gets it on open, every item without a frame.
        sqlite3 *h = nullptr;
        check(sqlite3_open(db_path.u8string().c_str(), &h) == SQLITE_OK &&
            sqlite3_exec(h, "ALTER TABLE board_item DROP COLUMN frame;", nullptr, nullptr, nullptr) == SQLITE_OK,
            "boards: make an old catalog");
        sqlite3_close(h);
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "boards: migrate: " + db.last_error());
        board* bd = lib.get_boards().empty() ? nullptr : lib.get_boards()[0];
        check(bd && bd->get_items().size() == 2 && bd->find_item(id_a)->frame < 0 && bd->find_item(id_a)->x == 99,
            "boards: an old catalog migrates with no frames");
        board_item it = *bd->find_item(id_a);
        it.frame = 12.5;
        check(lib.place_on_board(bd, {it}), "boards: a frame saves after migration");
    }
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "boards: reopen: " + db.last_error());
        check(lib.get_boards().size() == 1, "boards: survive a reload");
        board* bd = lib.get_boards()[0];
        check(bd->get_db_id() == board_id && bd->get_name() == "Autumn" && bd->get_query() == "ext:png",
            "boards: name and query survive");
        check(bd->get_items().size() == 2, "boards: items survive");
        check(bd->find_item(id_a) && bd->find_item(id_a)->frame == 12.5 && bd->find_item(id_b)->frame < 0,
            "boards: paused frames survive a reload");
        const board_item *a = bd->find_item(id_a);
        check(a && a->x == 99 && a->y == 98 && a->scale == 0.5 && a->z == 7, "boards: position, scale and order survive");
        check(lib.unplace_from_board(bd, {id_a, id_c}) && bd->get_items().size() == 1 && !bd->find_item(id_a),
            "boards: unplace (a file never placed is ignored)");
        file* b = lib.find_file((pics / "b.png").u8string());
        check(b && lib.remove_file(b) && bd->get_items().empty(), "boards: removing a file drops its item");
        board* second = lib.add_board("Second", "");
        check(second && lib.get_boards().size() == 2, "boards: a second board");
        check(lib.delete_board(bd) && lib.get_boards().size() == 1 && lib.find_file((pics / "a.png").u8string()),
            "boards: deleting a board keeps the files");
    }
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "boards: reopen again: " + db.last_error());
        check(lib.get_boards().size() == 1 && lib.get_boards()[0]->get_name() == "Second" && lib.get_files().size() == 2,
            "boards: deletions survive a reload");
    }
}

static void video_marks(const std::filesystem::path &dir)
{
    // Lists of marks.
    std::vector<video_mark> marks = normalize_marks({ {20.5, "  red\n coat\t"}, {-1.0, "bad"}, {3.25, ""}, {20.5, "again"},
        {3.25, "door"}, {std::nan(""), "bad"} });
    check(marks.size() == 2 && marks[0] == video_mark{3.25, "door"} && marks[1] == video_mark{20.5, "red coat"},
        "marks are sorted, cleaned and one per time");
    std::string note;
    for(int i = 0; i < 400; i++)
        note += "\u00e7";
    check(normalize_marks({ {1.0, note} })[0].note == note.substr(0, 600), "a long note is cut between characters");
    check(normalize_marks({ {1.0, std::string(299, 'a') + " b"} })[0].note == std::string(299, 'a'), "a cut note has no space at its end");
    check(mark_near(marks, 3.252) == 0 && mark_near(marks, 3.3) == -1 && mark_near(marks, 14.0, 60.0) == 1 && mark_near({}, 1.0, 9.0) == -1,
        "the mark near a time");
    check(next_mark(marks, 0.0) == 0 && next_mark(marks, 3.25) == 1 && next_mark(marks, 20.5) == -1, "the next mark");
    check(previous_mark(marks, 20.5) == 0 && previous_mark(marks, 21.0) == 1 && previous_mark(marks, 21.0, 1.0) == 0 &&
        previous_mark(marks, 3.25) == -1, "the previous mark, and past one just passed");
    check(frame_file_name("C:\\Video\\Show 2024.mp4", 754.567) == "Show 2024 00.12.34.567.png", "the name of a saved frame");
    check(frame_file_name("/v/a.b.mkv", 36000.0) == "a.b 10.00.00.000.png" && frame_file_name("x", 0.9996) == "x 00.00.01.000.png",
        "the name of a saved frame: dots, hours, rounding");
    std::string longest;
    for(int i = 0; i < 100; i++)
        longest += "\u00e7\u00e3";
    std::string cut = frame_file_name("/v/" + longest + "x.mp4", 1.0);
    check(cut == longest.substr(0, 180) + " 00.00.01.000.png", "a long video name is cut");
    check(frame_file_name("/v/a" + longest + ".mp4", 1.0) == "a" + longest.substr(0, 178) + " 00.00.01.000.png",
        "a long video name is cut between characters");

    const std::filesystem::path db_path = dir / "core_test_marks.db", json = dir / "core_test_marks.json";
    remove_db(db_path);
    const double odd = 1001.0 / 24000.0 * 7.0;  // a frame time with no short decimal form
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "open database for marks: " + db.last_error());
        file* video = lib.add_file("/v/show.mp4");
        file* one = lib.add_file("/inbox/one.png");
        file* two = lib.add_file("/inbox/two.png");
        check(video->get_marks().empty() && !one->get_frame_source() && !lib.source_video(one), "no marks and no source at first");
        check(lib.set_marks(video, { {20.0, "coat"}, {odd, ""} }) && video->get_marks().size() == 2 &&
            video->get_marks()[0].time == odd, "set_marks keeps them sorted: " + db.last_error());
        check(!lib.set_marks(nullptr, {}), "marks of nullptr are refused");
        check(lib.set_frame_source(one, {"/v/show.mp4", 20.0}) && lib.set_frame_source(two, {"/v/show.mp4", odd}),
            "set_frame_source: " + db.last_error());
        check(!lib.set_frame_source(one, {"/v/show.mp4", -1.0}) && !lib.set_frame_source(one, {"/inbox/one.png", 1.0}),
            "a bad time and a frame of itself are refused");
        std::vector<file*> of = lib.frames_of(video);
        check(of.size() == 2 && of[0] == two && of[1] == one && lib.source_video(one) == video, "the frames of a video, by time");

        // Renaming the video keeps its marks, and its frames follow it.
        check(lib.relink(video, "/v/renamed.mp4") && one->get_frame_source()->video == "/v/renamed.mp4" &&
            lib.source_video(two) == video && video->get_marks().size() == 2, "frames follow a renamed video");

        // Taking the video out leaves its frames naming it; undo brings marks and link back.
        std::vector<file_snapshot> snap = lib.snapshot_files({ video });
        check(lib.remove_file(video) && !lib.source_video(one) && one->get_frame_source() &&
            one->get_frame_source()->video == "/v/renamed.mp4", "a frame remembers a video taken out");
        check(lib.restore_files(snap) == 1, "restore the video");
        video = lib.find_file("/v/renamed.mp4");
        check(video && video->get_marks().size() == 2 && video->get_marks()[1].note == "coat" && lib.frames_of(video).size() == 2,
            "restoring a video brings its marks and frames back");

        snap = lib.snapshot_files({ one });
        check(lib.remove_file(one) && lib.frames_of(video).size() == 1, "a removed frame is no longer the video's");
        check(lib.restore_files(snap) == 1 && lib.frames_of(video).size() == 2, "restoring a frame brings its source back");
        std::string error;
        check(export_catalog(lib, json, error), "export marks: " + error);
    }
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "reopen database for marks: " + db.last_error());
        file* video = lib.find_file("/v/renamed.mp4");
        file* one = lib.find_file("/inbox/one.png");
        check(video && video->get_marks().size() == 2 && video->get_marks()[0] == video_mark{odd, ""} &&
            video->get_marks()[1] == video_mark{20.0, "coat"}, "marks survive a reload");
        check(one && lib.source_video(one) == video && one->get_frame_source()->time == 20.0 && lib.frames_of(video).size() == 2,
            "frame sources survive a reload");

        // A move found by the watcher takes the frames along too.
        std::vector<scanned_file> found(1);
        check(lib.watch_folder("/v"), "watch the videos");
        found[0].path = "/v/sub/renamed.mp4";
        found[0].identity = "id-1";
        video->set_identity("id-1");
        watch_sync sync = lib.sync_watched(found);
        check(sync.relinked.size() == 1 && lib.source_video(one) == video && lib.frames_of(video).size() == 2,
            "frames follow a video the watcher found moved");

        check(lib.set_marks(video, { {20.0, "wool coat"} }) && lib.set_frame_source(one, {}) && !one->get_frame_source() &&
            lib.frames_of(video).size() == 1, "change the marks, forget a source");
    }
    {
        // The second window reads one file's marks from the catalog, read only.
        database db;
        std::vector<video_mark> read;
        check(db.open_read_only(db_path) && db.read_marks("/v/sub/renamed.mp4", read) && read.size() == 1 &&
            read[0] == video_mark{20.0, "wool coat"}, "read one file's marks: " + db.last_error());
#ifdef _WIN32
        {
            // A drive letter typed in lower case is the same file.
            library lib;
            database drive;
            check(drive.open(dir / "core_test_drive.db") && open_library(lib, drive) &&
                lib.set_marks(lib.add_file("c:\\v\\a.mp4"), { {1.0, ""} }) && drive.read_marks("c:\\v\\a.mp4", read) &&
                read.size() == 1, "marks are found whatever the case of the drive letter: " + drive.last_error());
        }
        remove_db(dir / "core_test_drive.db");
#endif
        check(db.read_marks("/v/none.mp4", read) && read.empty(), "a file not in the catalog has no marks");
        frame_source from;
        check(db.read_frame_source("/inbox/two.png", from) && from == frame_source{"/v/sub/renamed.mp4", odd} &&
            db.read_frame_source("/inbox/one.png", from) && from.empty(), "read one file's frame source: " + db.last_error());
        library lib;
        check(db.load(lib), "load marks read only: " + db.last_error());
        file* two = lib.find_file("/inbox/two.png");
        check(two && lib.source_video(two) == lib.find_file("/v/sub/renamed.mp4") && lib.frames_of(lib.source_video(two)).size() == 1,
            "a moved video's frames point to it after a reload");
    }
    {
        // The catalog file: marks and sources go out and come back, and never replace the ones already there.
        library lib;
        file* video = lib.add_file("/v/renamed.mp4");
        lib.set_marks(video, { {5.0, "mine"} });
        lib.add_file("/inbox/two.png");
        catalog_import in = import_catalog(lib, json);
        file* one = lib.find_file("/inbox/one.png");
        file* two = lib.find_file("/inbox/two.png");
        check(in.ok && video->get_marks().size() == 1 && video->get_marks()[0].note == "mine", "import keeps the marks a video has: " + in.error);
        check(one && two && one->get_frame_source() && two->get_frame_source() && two->get_frame_source()->time == odd &&
            lib.frames_of(video).size() == 2, "import brings frame sources back");
        library empty;
        in = import_catalog(empty, json);
        video = empty.find_file("/v/renamed.mp4");
        check(in.ok && video && video->get_marks().size() == 2 && video->get_marks()[0].time == odd, "import brings marks back exactly");
        std::ofstream(json, std::ios::binary) << "{\"format\": \"corpus-catalog\", \"version\": 1, \"files\": [{\"path\": \"/a.mp4\", "
            "\"marks\": [{\"time\": -4}, {\"time\": 2, \"note\": \"ok\"}, 7, {\"note\": \"x\"}], "
            "\"frame_of\": {\"video\": \"/a.mp4\", \"time\": 1}}]}";
        library odd_one;
        in = import_catalog(odd_one, json);
        video = odd_one.find_file("/a.mp4");
        check(in.ok && video && video->get_marks().size() == 1 && !video->get_frame_source(), "import skips marks and sources that make no sense");
#ifdef _WIN32
        std::ofstream(json, std::ios::binary) << "{\"format\": \"corpus-catalog\", \"version\": 1, \"files\": [{\"path\": \"c:\\\\a.png\", "
            "\"frame_of\": {\"video\": \"C:\\\\a.png\", \"time\": 1}}]}";
        library drives;
        file* kept = drives.add_file("C:\\a.png");
        in = import_catalog(drives, json);
        check(in.ok && !kept->get_frame_source(), "import skips a frame of itself under another drive letter case: " + in.error);
#endif
    }
    // A catalog from before the marks: read only it loads without them, and opening it adds the tables.
    {
        sqlite3 *h = nullptr;
        sqlite3_open(db_path.u8string().c_str(), &h);
        check(sqlite3_exec(h, "DROP TRIGGER video_moved; DROP TABLE frame_source; DROP TABLE file_mark;", nullptr, nullptr,
            nullptr) == SQLITE_OK, "make a catalog from before marks");
        sqlite3_close(h);
        {
            database db;
            library lib;
            std::vector<video_mark> read;
            frame_source from;
            check(db.open_read_only(db_path) && db.load(lib) && db.read_marks("/v/sub/renamed.mp4", read) && read.empty() &&
                db.read_frame_source("/inbox/two.png", from) && from.empty(), "read only: a catalog from before marks loads: " + db.last_error());
        }
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "open a catalog from before marks: " + db.last_error());
        check(lib.set_marks(lib.find_file("/v/sub/renamed.mp4"), { {1.0, ""} }), "an older catalog takes marks: " + db.last_error());
        // The database refuses: memory stays as it was.
        sqlite3_open(db_path.u8string().c_str(), &h);
        sqlite3_exec(h, "CREATE TRIGGER no_marks BEFORE INSERT ON file_mark BEGIN SELECT RAISE(ABORT, 'no'); END;", nullptr, nullptr, nullptr);
        sqlite3_close(h);
        file* video = lib.find_file("/v/sub/renamed.mp4");
        std::vector<video_mark> read;
        check(!lib.set_marks(video, { {2.0, ""}, {3.0, ""} }) && video->get_marks().size() == 1 && video->get_marks()[0].time == 1.0 &&
            db.read_marks("/v/sub/renamed.mp4", read) && read == video->get_marks(), "marks the database refuses change nothing");
    }
    std::filesystem::remove(json);
    remove_db(db_path);
}

static void tag_notes(const std::filesystem::path &dir)
{
    namespace fs = std::filesystem;
    const fs::path db_path = dir / "core_test_notes.db";
    const fs::path pics = dir / "notes-pics", out = dir / "notes-out";
    fs::remove_all(pics);
    fs::remove_all(out);
    fs::create_directories(pics);
    touch(pics / "blood.png", "png-bytes");
    touch(pics / "jacket.jpg", "jpg-bytes");
    touch(pics / "clip.mp4", "video");
    remove_db(db_path);
    tag_attrs full;
    full.note = "Took the cut.\nRefused the studs \"all\" \xC3\xA7";
    full.creator = "Tom Ford";
    full.year = "c. 1996";
    full.url = "https://example.org/a?b=1";
    full.taken = "the collar";
    full.refused = "the chrome";
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "notes: open: " + db.last_error());
        file* a = lib.add_file((pics / "blood.png").u8string());
        file* b = lib.add_file((pics / "jacket.jpg").u8string());
        file* c = lib.add_file((pics / "clip.mp4").u8string());
        tag* ref = lib.retrieve_tag("ref/ysl-blood-luster");
        tag* plain = lib.retrieve_tag("motif/fang");
        check(ref && plain && ref->get_attrs().empty(), "notes: a new tag has none");
        check(lib.set_tag_attrs(ref, full) && ref->get_attrs() == full, "notes: set");
        check(lib.set_tag_attrs(plain, tag_attrs()), "notes: setting an empty record is fine");
        check(!lib.set_tag_attrs(nullptr, full), "notes: nullptr refused");
        check(lib.edit_files({a, b, c}, {ref}, true) == 6, "notes: tag the files (and ref)");
        lib.tag_files({a, b}, {"source/saint-laurent", "status/devoured", "rights/inspiration", "motif/fang",
            "colour/oxblood", "maison/piece/03-flare_jeans", "ref/other"});
        tag_attrs just_note;
        just_note.note = "keep me";
        lib.set_tag_attrs(lib.retrieve_tag("maison/piece/03-flare_jeans"), just_note);
    }
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "notes: reopen: " + db.last_error());
        tag* ref = lib.find_tag("REF/ysl-blood-luster");
        check(ref && ref->get_attrs() == full, "notes: survive a reload with every field intact (newline, quotes, accents)");
        check(lib.find_tag("maison/piece/03-flare_jeans")->get_attrs().note == "keep me", "notes: a plain note survives");
        check(lib.find_tag("motif/fang")->get_attrs().empty(), "notes: untouched tags stay empty");

        // Markdown.
        tag_export_result r = export_tag_markdown(lib, ref, out);
        check(r.ok && r.pictures == 2 && r.file.filename() == "ysl-blood-luster.md", "notes: export: " + r.error);
        const std::string md = read_all(r.file);
        check(md.find("# ysl-blood-luster\n") == 0, "notes: md title");
        check(md.find("**Source:** saint-laurent · **Creator:** Tom Ford · **Year:** c. 1996 · **Link:** https://example.org/a?b=1 "
            "· **Status:** devoured · **Rights:** inspiration") != std::string::npos, "notes: md header line: " + md);
        check(md.find("Took the cut.\nRefused the studs") != std::string::npos, "notes: md note");
        check(md.find("**Taken:** the collar") != std::string::npos && md.find("**Refused:** the chrome") != std::string::npos,
            "notes: md taken and refused");
        check(md.find("**Used in:** [[03 flare jeans]]") != std::string::npos, "notes: md used in");
        check(md.find("**Tags:** colour/oxblood, motif/fang") != std::string::npos, "notes: md tags (leaves only, no ref/source/maison): " + md);
        check(md.find("![](ysl-blood-luster-1.png) ![](ysl-blood-luster-2.jpg)") != std::string::npos, "notes: md pictures: " + md);
        check(fs::exists(out / "ysl-blood-luster-1.png") && fs::exists(out / "ysl-blood-luster-2.jpg") &&
            !fs::exists(out / "ysl-blood-luster.md.tmp"), "notes: pictures written, no temp left");
        // A callback replaces the copy.
        tag_export_options options;
        options.max_pictures = 1;
        options.make_thumbnail = [](const std::string &, const fs::path &base) {
            fs::path p = base;
            p += ".jpg";
            std::ofstream(p) << "thumb";
            return p;
        };
        r = export_tag_markdown(lib, ref, out, options);
        check(r.ok && r.pictures == 1 && read_all(out / "ysl-blood-luster-1.jpg") == "thumb", "notes: thumbnail callback");
        // Branch export: ref/ysl-blood-luster and ref/other are leaves.
        std::vector<tag_export_result> all = export_tags_under(lib, "ref", out);
        check(all.size() == 2 && all[0].ok && all[1].ok && fs::exists(out / "other.md"), "notes: export under a branch");
        tag_export_result bare = export_tag_markdown(lib, lib.find_tag("ref/other"), out);
        const std::string small = read_all(bare.file);
        check(small.find("**Source:**") != std::string::npos && small.find("Taken") == std::string::npos, "notes: lines with nothing to say are left out");

        // Backup round trip into a fresh library, and fill-only on a second import.
        const fs::path json = dir / "notes-backup.json";
        std::string error;
        check(export_catalog(lib, json, error), "notes: export catalog: " + error);
        library lib2;
        catalog_import imp = import_catalog(lib2, json);
        tag* back = lib2.find_tag("ref/ysl-blood-luster");
        check(imp.ok && back && back->get_attrs() == full, "notes: catalog round trip: " + imp.error);
        tag_attrs mine;
        mine.note = "mine";
        lib2.set_tag_attrs(back, mine);
        imp = import_catalog(lib2, json);
        check(imp.ok && back->get_attrs().note == "mine" && back->get_attrs().creator == "Tom Ford",
            "notes: importing fills gaps and keeps what is there");
        fs::remove(json);

        // Rename keeps, and undo/redo of rename and delete bring the note back.
        tag_change change;
        tag* renamed = nullptr;
        check(lib.rename_tag(ref, "ref/ysl-luster", &renamed, &change) == rename_result::Renamed && renamed->get_attrs() == full,
            "notes: rename keeps the note");
        check(lib.apply_tag_change(change, true) >= 0 && lib.find_tag("ref/ysl-blood-luster")
            && lib.find_tag("ref/ysl-blood-luster")->get_attrs() == full && !lib.find_tag("ref/ysl-luster"), "notes: undo of a rename");
        check(lib.apply_tag_change(change, false) >= 0 && lib.find_tag("ref/ysl-luster")->get_attrs() == full, "notes: redo of a rename");
        tag* t = lib.find_tag("ref/ysl-luster");
        check(lib.delete_tag(t, &change), "notes: delete");
        check(lib.apply_tag_change(change, true) >= 0 && lib.find_tag("ref/ysl-luster")
            && lib.find_tag("ref/ysl-luster")->get_attrs() == full, "notes: undo of a delete brings the note back");

        // Merge folds fields.
        tag* x = lib.retrieve_tag("ref/x");
        tag* y = lib.retrieve_tag("ref/y");
        tag_attrs xa, ya;
        xa.note = "from x";
        xa.creator = "X";
        ya.note = "from y";
        ya.creator = "Y";
        ya.year = "1999";
        lib.set_tag_attrs(x, xa);
        lib.set_tag_attrs(y, ya);
        tag* into = nullptr;
        check(lib.rename_tag(x, "ref/y", &into, &change) == rename_result::Merged && into == y, "notes: merge");
        check(y->get_attrs().note == "from y\n\nfrom x" && y->get_attrs().creator == "Y" && y->get_attrs().year == "1999",
            "notes: merge joins notes, survivor's one-line fields win, gaps fill");
        check(lib.apply_tag_change(change, true) >= 0 && lib.find_tag("ref/x") && lib.find_tag("ref/x")->get_attrs() == xa, "notes: undo of a merge restores the merged tag's note");
        check(lib.find_tag("ref/y")->get_attrs() == ya, "notes: undo of a merge puts the survivor's note back (not doubled)");
        check(lib.apply_tag_change(change, false) >= 0 && lib.find_tag("ref/y")->get_attrs().note == "from y\n\nfrom x",
            "notes: redo of a merge folds again");
        lib.apply_tag_change(change, true);
        check(lib.set_tag_attrs(lib.find_tag("ref/x"), tag_attrs()) && lib.find_tag("ref/x")->get_attrs().empty(), "notes: clear");

        // Same last level under different parents, a device name, stale pictures, a picture that can't be copied.
        const fs::path out2 = dir / "notes-out2";
        fs::remove_all(out2);
        file* pa = lib.find_file((pics / "blood.png").u8string());
        file* pb = lib.find_file((pics / "jacket.jpg").u8string());
        tag* j1 = lib.retrieve_tag("ref/ysl/jacket");
        tag* j2 = lib.retrieve_tag("ref/Owens/Jacket");
        tag* dev = lib.retrieve_tag("ref/nul");
        lib.edit_files({pa}, {j1, dev}, true);
        lib.edit_files({pb}, {j2}, true);
        std::vector<tag_export_result> both = export_tags_under(lib, "ref", out2);
        std::set<std::string> names;
        for(const tag_export_result &e : both)
            names.insert(fold_case(e.file.filename().u8string()));
        check(names.count("jacket.md") == 1 && names.count("jacket (ysl).md") + names.count("jacket (owens).md") == 1,
            "notes: equal last levels get different files");
        check(names.count("_nul.md") == 1 && !fs::exists(out2 / "nul.md"), "notes: device names are prefixed");
        for(const tag_export_result &e : both)
            check(e.ok, "notes: export under ref: " + e.error);
        check(read_all(out2 / "jacket-1.png").size() + read_all(out2 / "jacket-1.jpg").size() > 0 ||
            read_all(out2 / "jacket (ysl)-1.png").size() > 0 || read_all(out2 / "jacket (owens)-1.jpg").size() > 0,
            "notes: each duplicate keeps its own picture");
        // The first note listed _nul-1.png; an earlier, longer one also listed _nul-9.jpg. The user's own _nul-7.jpg
        // and _nul-notes.jpg have the same look but were never linked.
        touch(out2 / "_nul-9.jpg", "stale");
        touch(out2 / "_nul-7.jpg", "mine");
        touch(out2 / "_nul-notes.jpg", "keep");
        {
            std::ofstream n(out2 / "_nul.md", std::ios::binary | std::ios::app);
            n << "\n![](_nul-9.jpg)\n";
        }
        tag_export_result again = export_tag_markdown(lib, dev, out2);
        check(again.ok && !fs::exists(out2 / "_nul-9.jpg") && read_all(out2 / "_nul-7.jpg") == "mine" &&
            fs::exists(out2 / "_nul-notes.jpg"), "notes: only pictures the old note linked to go; unrelated ones stay");
        file* gone = lib.add_file((pics / "gone.png").u8string());
        lib.edit_files({gone}, {j1}, true);
        again = export_tag_markdown(lib, j1, out2);
        check(again.ok && again.pictures_failed == 1, "notes: a picture that can't be copied is counted");
        lib.remove_file(gone);
        fs::remove_all(out2);
    }
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "notes: reopen again");
        check(lib.find_tag("ref/x") && lib.find_tag("ref/x")->get_attrs().empty(), "notes: a cleared note stays cleared");
        check(lib.find_tag("ref/y") && lib.find_tag("ref/y")->get_attrs().note == "from y", "notes: undone merge persisted");
        check(lib.find_tag("ref/ysl-luster")->get_attrs() == full, "notes: undone delete persisted");
        tag* y = lib.find_tag("ref/y");
        check(lib.delete_tag(y), "notes: delete a noted tag");
    }
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "notes: reopen after delete");
        sqlite3* h = nullptr;
        check(sqlite3_open(db_path.u8string().c_str(), &h) == SQLITE_OK, "notes: raw open");
        sqlite3_stmt* st = nullptr;
        sqlite3_prepare_v2(h, "SELECT count(*) FROM tag_attr WHERE tag_id NOT IN (SELECT id FROM tags);", -1, &st, nullptr);
        check(sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) == 0, "notes: no orphan rows after a delete");
        sqlite3_finalize(st);
        sqlite3_close(h);
    }
    remove_db(db_path);
    fs::remove_all(pics);
    fs::remove_all(out);
}

static void catalog_backup(const std::filesystem::path &dir)
{
    namespace fs = std::filesystem;
    fs::path work = dir / "backup-test";
    fs::remove_all(work);
    fs::create_directories(work);
    fs::path db_path = work / "a.db";
    std::string odd = "/music/caf\xC3\xA9 \"quoted\" \\ back\tslash.mp3";

    // Export a catalog with odd paths, tags, progress, a watched folder and an empty tag.
    std::string exported = (work / "export.json").u8string();
    {
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "backup: open");
        file* f1 = lib.add_file(odd);
        file* f2 = lib.add_file("/books/novel.epub");
        file* f3 = lib.add_file("/pics/plain.png");
        tag* t1 = lib.retrieve_tag("Music");
        tag* t2 = lib.retrieve_tag("Caf\xC3\xA9");
        lib.edit_file(f1, t1, true);
        lib.edit_file(f1, t2, true);
        lib.edit_file(f2, t1, true);
        lib.retrieve_tag("empty");
        reading_progress p;
        p.position = 41;
        p.length = 300;
        p.location = "epubcfi(/6/4)";
        lib.set_progress(f2, p);
        lib.watch_folder((work / "watched").u8string());
        (void)f3;
        std::string error;
        check(export_catalog(lib, exported, error), "backup: export " + error);
        check(!fs::exists(exported + ".tmp"), "backup: no temporary export left");
        lib.attach(nullptr);
    }

    // Import into an empty library: everything comes back.
    {
        library lib;
        catalog_import r = import_catalog(lib, exported);
        check(r.ok && r.files_added == 3 && r.skipped == 0, "backup: import into empty");
        file* f1 = lib.find_file(odd);
        check(f1 && tag_names(f1) == std::set<std::string>{"Music", "Caf\xC3\xA9"}, "backup: odd path and its tags");
        file* f2 = lib.find_file("/books/novel.epub");
        check(f2 && f2->get_progress() && f2->get_progress()->position == 41 && f2->get_progress()->length == 300
            && f2->get_progress()->location == "epubcfi(/6/4)", "backup: progress");
        check(lib.find_tag("empty") && lib.get_tags().size() == 3, "backup: empty tag kept");
        check(lib.watched_folders().size() == 1, "backup: watched folder");
    }

    // Import into a library that already has some of it: merge, never remove or replace.
    {
        database db;
        library lib;
        fs::path db2 = work / "b.db";
        check(db.open(db2) && open_library(lib, db), "backup: open second");
        file* f1 = lib.add_file(odd);
        lib.edit_file(f1, lib.retrieve_tag("MUSIC"), true);
        file* mine = lib.add_file("/mine/only.txt");
        lib.edit_file(mine, lib.retrieve_tag("mine"), true);
        catalog_import r = import_catalog(lib, exported);
        check(r.ok && r.files_added == 2 && r.files_updated == 1, "backup: merge counts");
        check(tag_names(lib.find_file(odd)) == std::set<std::string>{"MUSIC", "Caf\xC3\xA9"}, "backup: tags merged case-insensitively");
        check(lib.find_file("/mine/only.txt") && tag_names(lib.find_file("/mine/only.txt")) == std::set<std::string>{"mine"}, "backup: own files untouched");
        check(lib.get_files().size() == 4, "backup: no duplicates");
        check(import_catalog(lib, exported).files_added == 0, "backup: importing twice adds nothing");
        lib.attach(nullptr);
        db.close();
        database again;
        library reloaded;
        check(again.open(db2) && open_library(reloaded, again) && reloaded.get_files().size() == 4
            && reloaded.find_file("/books/novel.epub") && reloaded.find_file("/books/novel.epub")->get_progress(), "backup: import is saved");
    }

    // Bad files change nothing.
    {
        library lib;
        touch(work / "bad.json", "{\"format\": \"other\", \"files\": []}");
        touch(work / "broken.json", "{\"format\": \"corpus-catalog\", \"version\": 1, \"files\": [");
        touch(work / "newer.json", "{\"format\": \"corpus-catalog\", \"version\": 99, \"files\": []}");
        check(!import_catalog(lib, work / "bad.json").ok && !import_catalog(lib, work / "broken.json").ok
            && !import_catalog(lib, work / "newer.json").ok && !import_catalog(lib, work / "missing.json").ok, "backup: bad files refused");
        touch(work / "partial.json", "{\"format\": \"corpus-catalog\", \"version\": 1, \"files\": [{\"path\": \"/x\", \"tags\": [\"ok\", \"bad tag\", 5]}, 7, {\"path\": \"\"}]}");
        catalog_import r = import_catalog(lib, work / "partial.json");
        check(r.ok && r.files_added == 1 && r.skipped == 4 && tag_names(lib.find_file("/x")) == std::set<std::string>{"ok"}, "backup: invalid entries skipped");
        touch(work / "unicode.json", "{\"format\": \"corpus-catalog\", \"version\": 1, \"files\": [{\"path\": \"/\\u00e9\\ud83d\\ude00\", \"tags\": []}]}");
        check(import_catalog(lib, work / "unicode.json").ok && lib.find_file("/\xC3\xA9\xF0\x9F\x98\x80"), "backup: \\u escapes and surrogates");
    }

    // A failed database write rolls the import back.
    {
        database db;
        library lib;
        fs::path db3 = work / "c.db";
        check(db.open(db3) && open_library(lib, db), "backup: open third");
        db.close();
        check(!import_catalog(lib, exported).ok, "backup: import fails when the database does");
        lib.attach(nullptr);
    }

    // Rolling database backups.
    {
        database db;
        library lib;
        fs::path folder = work / "backups";
        check(db.open(work / "d.db") && open_library(lib, db), "backup: open fourth");
        backup_result empty = backup_database(db, folder, 3, 0);
        check(empty.ok && !empty.made && list_backups(folder).empty(), "backup: an empty catalog is not backed up");
        file* f = lib.add_file("/a/b.txt");
        lib.edit_file(f, lib.retrieve_tag("t"), true);
        backup_result first = backup_database(db, folder, 3, 3600);
        check(first.ok && first.made && fs::exists(first.file), "backup: first backup made");
        backup_result soon = backup_database(db, folder, 3, 3600);
        check(soon.ok && !soon.made, "backup: not again within the interval");
        std::string error;
        check(database::verify_file(first.file, error), "backup: backup verifies " + error);
        for(int i = 0; i < 4; i++)
            check(backup_database(db, folder, 3, 0).made, "backup: forced backup");
        std::vector<backup_info> list = backup_database(db, folder, 3, 0).ok ? list_backups(folder) : std::vector<backup_info>{};
        check(list.size() == 3 && list[0].when > list[1].when && list[1].when > list[2].when, "backup: only the newest are kept");
        touch(folder / "notes.txt", "keep me");
        touch(folder / "corpus-xx.db", "not a backup");
        backup_database(db, folder, 1, 0);
        check(list_backups(folder).size() == 1 && fs::exists(folder / "notes.txt") && fs::exists(folder / "corpus-xx.db"), "backup: other files left alone");

        // Restore it over a damaged catalog.
        fs::path newest = list_backups(folder).front().file;
        lib.attach(nullptr);
        db.close();
        touch(work / "d.db", "garbage");
        touch(work / "d.db-wal", "stale");
        check(restore_database(newest, work / "d.db", error), "backup: restore " + error);
        check(fs::exists(work / "d.db.before-restore") && !fs::exists(work / "d.db-wal"), "backup: old file kept aside, wal removed");
        check(fs::exists(work / "d.db.before-restore-wal"), "backup: the old catalog's journal goes aside with it");
        database restored;
        library back;
        check(restored.open(work / "d.db") && open_library(back, restored) && back.find_file("/a/b.txt")
            && tag_names(back.find_file("/a/b.txt")) == std::set<std::string>{"t"}, "backup: restored catalog opens with its data");
        back.attach(nullptr);
        restored.close();
        check(!restore_database(work / "d.db.before-restore", work / "e.db", error) && !fs::exists(work / "e.db"), "backup: garbage refused");
        {
            // A copy that fails (the staging name is taken by a folder) leaves the catalog as it was.
            fs::create_directories(work / "f.db.restoring" / "x");
            fs::copy_file(work / "d.db", work / "f.db");
            auto before_size = fs::file_size(work / "f.db");
            check(!restore_database(newest, work / "f.db", error) && fs::file_size(work / "f.db") == before_size &&
                !fs::exists(work / "f.db.before-restore"), "backup: failed restore keeps the catalog");
        }
        check(!database::verify_file(work / "missing.db", error), "backup: missing file refused");
    }
    fs::remove_all(work);
}

// Hardening from the 2026-11 audits: nesting, undo of a removal with boards, bulk untag, hostile import files.
static void robustness(const std::filesystem::path &dir)
{
    namespace fs = std::filesystem;

    // Deeply nested or very long queries are refused, not a stack overflow.
    {
        auto repeated = [](const std::string &unit, int n) { std::string out; for(int i = 0; i < n; i++) out += unit; return out; };
        check(ParseQuery(repeated("(", 100) + "cat" + repeated(")", 100)) != nullptr, "query: 100 levels of groups parse");
        check(ParseQuery(repeated("(", 100000) + "cat" + repeated(")", 100000)) == nullptr, "query: 100000 groups are refused");
        check(ParseQuery(repeated("-", 100) + "cat") != nullptr, "query: 100 negations parse");
        check(ParseQuery(repeated("-", 200000) + "cat") == nullptr, "query: 200000 negations are refused");
        check(ParseQuery(repeated("cat AND ", 500) + "dog") != nullptr, "query: a chain of 500 terms parses");
        check(ParseQuery(repeated("cat OR ", 100000) + "dog") == nullptr, "query: a chain of 100000 terms is refused");
        library lib;
        check(lib.search("{" + repeated("(", 50000) + "cat" + repeated(")", 50000) + "}").error == SearchError::BadExpression,
            "query: a nested search is a bad expression");
    }

    // File terms: the extension is compared the way the path is folded.
    {
        library lib;
        lib.add_file("/a/Song.MP3");
        lib.add_file("/a/caf\xC3\xA9.\xC3\xA9t\xC3\xA9");
        lib.add_file("/a/noext");
        check(paths(lib.search("ext:mp3").files) == std::set<std::string>{"/a/Song.MP3"}, "ext: case aside");
        check(paths(lib.search("ext:ETE").files).size() == 1 && paths(lib.search("ext:\xC3\xA9t\xC3\xA9").files).size() == 1,
            "ext: accents are folded like the path");
        check(lib.search("ext:mp").files.empty(), "ext: a prefix is not the extension");
    }

    // Tag names: separators and dashes at the ends.
    check(normalize_tag_name("A/_") == "A" && normalize_tag_name("_/A") == "A" && normalize_tag_name("A/-/") == "A" &&
        normalize_tag_name("/_/") == "" && normalize_tag_name("A/B") == "A/B", "tag names: trailing empty levels go");

    // Undo of Remove puts back where files sat on boards.
    {
        const fs::path db_path = dir / "core_test_robust.db";
        remove_db(db_path);
        database db;
        library lib;
        check(db.open(db_path) && open_library(lib, db), "robust: open: " + db.last_error());
        file* a = lib.add_file("/r/a.png");
        file* b = lib.add_file("/r/b.png");
        board* one = lib.add_board("One", "");
        board* two = lib.add_board("Two", "");
        const std::int64_t id_a = a->get_db_id(), id_b = b->get_db_id();
        board_item placed{id_a, 12.5, -3.0, 2.0, 4, 7.25};
        check(lib.place_on_board(one, {placed, {id_b, 1, 2, 1.0, 0, -1.0}}) && lib.place_on_board(two, {{id_a, 50, 60, 0.5, 1, -1.0}}),
            "robust: place on two boards");
        check(!lib.place_on_board(one, {{id_a, std::nan(""), 0, 1.0, 0, -1.0}}) && !lib.place_on_board(one, {{id_a, 0, 0, std::nan(""), 0, -1.0}})
            && !lib.place_on_board(one, {{id_a, 0, INFINITY, 1.0, 0, -1.0}}) && !lib.place_on_board(one, {{id_a, 0, 0, 1.0, 0, std::nan("")}}),
            "robust: NaN and infinite numbers on a board are refused");
        check(one->find_item(id_a)->x == 12.5, "robust: a refused batch changes nothing");
        lib.edit_file(a, lib.retrieve_tag("pic"), true);
        std::vector<file_snapshot> snap = lib.snapshot_files({a});
        check(snap.size() == 1 && snap[0].placements.size() == 2, "robust: the snapshot holds the board items");
        check(lib.remove_file(a) && !one->find_item(id_a) && !two->find_item(id_a), "robust: removal drops the items");
        check(lib.restore_files(snap) == 1, "robust: restore: " + db.last_error());
        file* back = lib.find_file("/r/a.png");
        check(back && back->get_db_id() == id_a, "robust: restored under its old id");
        const board_item *i1 = one->find_item(back->get_db_id()), *i2 = two->find_item(back->get_db_id());
        check(i1 && *i1 == placed && i2 && i2->x == 50 && i2->scale == 0.5, "robust: position, size, order and frame are back");
        check(one->get_items().size() == 2, "robust: nothing else changed on the board");
        // A board deleted in between is skipped, and a changed id follows the file.
        std::vector<file_snapshot> again = lib.snapshot_files({back});
        check(lib.remove_file(back) && lib.delete_board(two), "robust: remove and delete a board");
        file* squat = lib.add_file("/r/other.png");   // takes the freed id? either way the file comes back with items
        (void)squat;
        check(lib.restore_files(again) == 1, "robust: restore with a board gone");
        back = lib.find_file("/r/a.png");
        check(back && one->find_item(back->get_db_id()) && *one->find_item(back->get_db_id()) == [&] { board_item x = placed; x.file_id = back->get_db_id(); return x; }(),
            "robust: the item follows the file's id");
        lib.attach(nullptr);
        db.close();
        database db2;
        library reloaded;
        check(db2.open(db_path) && open_library(reloaded, db2), "robust: reopen");
        file* r = reloaded.find_file("/r/a.png");
        check(r && reloaded.get_boards().size() == 1 && reloaded.get_boards()[0]->find_item(r->get_db_id()), "robust: the items were saved");
        reloaded.attach(nullptr);
        db2.close();
        remove_db(db_path);
    }

    // Untagging many files of one tag is one pass, and the rest stay as they were.
    {
        library lib;
        const int n = 60000;
        std::vector<file*> all, some;
        for(int i = 0; i < n; i++)
        {
            file* f = lib.add_file("/u/" + std::to_string(i) + ".txt");
            all.push_back(f);
            if(i % 3 != 0)
                some.push_back(f);
        }
        check(lib.tag_files(all, {"big"}) == n, "untag: tag many");
        auto start = std::chrono::steady_clock::now();
        check(lib.edit_files(some, {lib.find_tag("big")}, false) == static_cast<int>(some.size()), "untag: remove from most");
        double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        tag* big = lib.find_tag("big");
        check(big && big->get_files().size() == all.size() - some.size(), "untag: the others keep the tag");
        bool right = true;
        for(const file* f : big->get_files())
            right = right && f->tagged(big) && std::stoi(f->get_path().substr(3)) % 3 == 0;
        for(const file* f : some)
            right = right && !f->tagged(big);
        check(right, "untag: both sides agree");
        check(took < 5.0, "untag: not quadratic (" + std::to_string(took) + " s)");
    }

    // A catalog file with hostile numbers and strings.
    {
        const fs::path work = dir / "robust-import";
        fs::remove_all(work);
        fs::create_directories(work);
        auto doc = [&](const std::string &progress)
        {
            touch(work / "c.json", "{\"format\": \"corpus-catalog\", \"version\": 1, \"files\": [{\"path\": \"/book.pdf\", \"tags\": [], \"progress\": " + progress + "}]}");
            library lib;
            catalog_import r = import_catalog(lib, work / "c.json");
            file* f = lib.find_file("/book.pdf");
            return std::make_pair(r.ok, f ? f->get_progress() != nullptr : false);
        };
        check(doc("{\"position\": 3, \"length\": 10, \"last_read\": 1700000000}") == std::make_pair(true, true), "import: a normal progress is kept");
        check(doc("{\"position\": 3}") == std::make_pair(true, true), "import: missing numbers stay zero");
        check(doc("{\"position\": 1e30, \"length\": 10}") == std::make_pair(true, false), "import: a number beyond int64 drops the progress");
        check(doc("{\"position\": 3, \"length\": 1e19}") == std::make_pair(true, false), "import: a length beyond int64 drops it too");
        check(doc("{\"position\": -1, \"length\": 10}") == std::make_pair(true, false), "import: a negative position drops it");
        check(doc("{\"position\": 11, \"length\": 10}") == std::make_pair(true, false), "import: a position past the length drops it");
        check(doc("{\"position\": 5, \"length\": 0}") == std::make_pair(true, true), "import: length 0 means unknown");
        check(doc("{\"position\": 1, \"length\": 10, \"last_read\": 1e300}") == std::make_pair(true, false), "import: a time beyond int64 drops it");
        for(const char *bad : { "{\"position\": 0x10}", "{\"position\": inf}", "{\"position\": nan}", "{\"position\": 01}", "{\"position\": 1.}",
            "{\"position\": 1e}", "{\"position\": +1}", "{\"position\": .5}", "{\"position\": -}" })
        {
            touch(work / "n.json", std::string("{\"format\": \"corpus-catalog\", \"version\": 1, \"files\": [{\"path\": \"/x\", \"progress\": ") + bad + "}]}");
            library lib;
            check(!import_catalog(lib, work / "n.json").ok, std::string("import: number form refused: ") + bad);
        }
        check(doc("{\"position\": 1.5e1, \"length\": 2E+1}") == std::make_pair(true, true), "import: JSON exponents and fractions parse");
        // A lone surrogate becomes U+FFFD; the text stays valid UTF-8.
        touch(work / "s.json", "{\"format\": \"corpus-catalog\", \"version\": 1, \"files\": [{\"path\": \"/a\\ud800b\\udc00c\", \"tags\": []}]}");
        library lib;
        check(import_catalog(lib, work / "s.json").ok && lib.find_file("/a\xEF\xBF\xBD" "b\xEF\xBF\xBD" "c"), "import: a lone surrogate is replaced");
        fs::remove_all(work);
    }
}

int main(int argc, char* argv[])
{
    std::filesystem::path dir = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::temp_directory_path();
    std::filesystem::create_directories(dir);

    tag_query_parsing();
    tag_query_malformed();
    tag_query_files();
    searching();
    library_views(dir);
    case_folding();
    edits();
    removal();
    removal_write_through(dir);
    drive_letter_duplicates(dir);
    identities(dir);
    moved_files(dir);
    mounted_inside(dir);
    migration(dir);
    reading_progress_tests(dir);
    folder_import(dir);
    nested_tags(dir);
    tag_model(dir);
    long_paths(dir);
    tagging_core(dir);
    bulk_removal(dir);
    restoring(dir);
    write_failures(dir);
    tag_case_duplicates(dir);
    watched_folders(dir);
    audio_tag_storage(dir);
    catalog_backup(dir);
    tag_notes(dir);
    boards(dir);
    video_marks(dir);
    robustness(dir);

    std::cout << (failures ? "FAILED" : "OK") << '\n';
    return failures ? 1 : 0;
}
