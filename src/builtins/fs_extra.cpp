#include "fs_extra.h"

#include "fs_api.h"

#include "ast.h"
#include "builtin_enum.h"
#include "path.h"
#include "runtime_state.h"
#include "valuetype.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <random>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

std::string path_text(const fs::path &path) {
    return ski::path_to_utf8(path);
}

fs::path text_path(const std::string &text) {
    return ski::path_from_utf8(text);
}

fs::path resolved_path(const std::string &text) {
    return text_path(thread_resolve_path(text));
}

struct value_t *make_string_list(const std::vector<std::string> &items) {
    struct list_value_t *result = newlistval();
    result->payload->items.reserve(items.size());
    for (const std::string &item : items)
        result->payload->items.push_back(newstrval(item.c_str()));
    return (value_t *)result;
}

bool require_string(const char *who, const struct value_t *value,
                    const char *what) {
    if (value->type == T_string)
        return true;
    yyerror("%s expects %s string, got %s", who, what, typename_of(value));
    return false;
}

std::vector<std::string> split_path_list(const std::string &text,
                                         char separator) {
    std::vector<std::string> parts;
    size_t start = 0;
    for (;;) {
        const size_t end = text.find(separator, start);
        if (end == std::string::npos) {
            parts.push_back(text.substr(start));
            return parts;
        }
        parts.push_back(text.substr(start, end - start));
        start = end + 1;
    }
}

bool is_executable_file(const fs::path &path) {
    std::error_code error;
    if (!fs::is_regular_file(path, error) || error)
        return false;
#if defined(_WIN32)
    return true;
#else
    return ::access(path.c_str(), X_OK) == 0;
#endif
}

bool wildcard_match(const std::string &pattern, const std::string &text) {
    size_t pattern_pos = 0;
    size_t text_pos = 0;
    size_t star = std::string::npos;
    size_t star_text = 0;
    while (text_pos < text.size()) {
        if (pattern_pos < pattern.size() &&
            (pattern[pattern_pos] == '?' ||
             pattern[pattern_pos] == text[text_pos])) {
            ++pattern_pos;
            ++text_pos;
        } else if (pattern_pos < pattern.size() &&
                   pattern[pattern_pos] == '*') {
            star = pattern_pos++;
            star_text = text_pos;
        } else if (star != std::string::npos) {
            pattern_pos = star + 1;
            text_pos = ++star_text;
        } else {
            return false;
        }
    }
    while (pattern_pos < pattern.size() && pattern[pattern_pos] == '*')
        ++pattern_pos;
    return pattern_pos == pattern.size();
}

std::string unique_suffix() {
    static std::atomic<unsigned long long> counter{0};
    static std::mt19937_64 engine([]() {
        std::random_device device;
        const unsigned long long seed =
            ((unsigned long long)device() << 32) ^ device();
        return seed == 0 ? 1ULL : seed;
    }());
    const unsigned long long serial = counter.fetch_add(1);
    const unsigned long long stamp =
        (unsigned long long)std::chrono::steady_clock::now()
            .time_since_epoch()
            .count();
    const unsigned long long value = engine() ^ stamp ^ (serial << 8);
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(16);
    for (int shift = 60; shift >= 0; shift -= 4)
        out.push_back(digits[(value >> shift) & 0xF]);
    return out;
}

bool has_wildcard(const std::string &component) {
    return component.find('*') != std::string::npos ||
           component.find('?') != std::string::npos;
}

/* `**` matches zero or more path components; other components use the
 * single-component wildcard matcher above. */
bool match_components(const std::vector<std::string> &pattern,
                      std::size_t pattern_pos,
                      const std::vector<std::string> &parts,
                      std::size_t part_pos) {
    if (pattern_pos == pattern.size())
        return part_pos == parts.size();
    if (pattern[pattern_pos] == "**") {
        for (std::size_t next = part_pos; next <= parts.size(); ++next) {
            if (match_components(pattern, pattern_pos + 1, parts, next))
                return true;
        }
        return false;
    }
    if (part_pos >= parts.size())
        return false;
    if (!wildcard_match(pattern[pattern_pos], parts[part_pos]))
        return false;
    return match_components(pattern, pattern_pos + 1, parts, part_pos + 1);
}

struct value_t *fs_do_listdir(const fs::path &directory, bool absolute,
                              bool sorted) {
    std::error_code error;
    const bool is_directory = fs::is_directory(directory, error);
    if (error) {
        ski_fs::report_error(error, "cannot inspect directory");
        return NULL;
    }
    if (!is_directory) {
        std::error_code exists_error;
        if (!fs::exists(directory, exists_error))
            ski_fs::raise_error("fs.not_found", "path does not exist");
        else
            ski_fs::raise_error("fs.not_dir", "path is not a directory");
        return NULL;
    }

    std::vector<std::string> names;
    fs::directory_iterator it(directory, error);
    const fs::directory_iterator end;
    while (!error && it != end) {
        names.push_back(absolute ? path_text(it->path())
                                 : path_text(it->path().filename()));
        it.increment(error);
    }
    if (error) {
        ski_fs::report_error(error, "cannot list directory");
        return NULL;
    }
    if (sorted)
        std::sort(names.begin(), names.end());
    return make_string_list(names);
}

struct value_t *fs_do_mkdir(const fs::path &path, bool recursive,
                            bool exist_ok) {
    std::error_code error;
    const bool created = recursive ? fs::create_directories(path, error)
                                   : fs::create_directory(path, error);
    if (error) {
        std::error_code exists_error;
        const bool is_directory = fs::is_directory(path, exists_error);
        if (!exists_error && is_directory) {
            if (exist_ok)
                return newboolval(false);
            ski_fs::raise_error("fs.already_exists", "path already exists");
            return NULL;
        }
        if (!exists_error && fs::exists(path, exists_error)) {
            ski_fs::raise_error("fs.not_dir",
                                  "path exists and is not a directory");
            return NULL;
        }
        ski_fs::report_error(error, "cannot create directory");
        return NULL;
    }
    if (!created) {
        std::error_code exists_error;
        const bool is_directory = fs::is_directory(path, exists_error);
        if (exists_error) {
            ski_fs::report_error(exists_error, "cannot inspect path");
            return NULL;
        }
        if (!is_directory) {
            ski_fs::raise_error("fs.not_dir",
                                  "path exists and is not a directory");
            return NULL;
        }
        if (!exist_ok) {
            ski_fs::raise_error("fs.already_exists", "path already exists");
            return NULL;
        }
        return newboolval(false);
    }
    return newboolval(true);
}

struct value_t *fs_do_remove(const fs::path &path, bool recursive,
                             bool missing_ok) {
    std::error_code error;
    if (recursive) {
        const std::uintmax_t removed = fs::remove_all(path, error);
        if (error) {
            ski_fs::report_error(error, "cannot remove path");
            return NULL;
        }
        if (removed == 0 && !missing_ok) {
            ski_fs::raise_error("fs.not_found", "path does not exist");
            return NULL;
        }
        return newboolval(removed > 0);
    }
    std::error_code status_error;
    const bool is_directory = fs::is_directory(path, status_error);
    if (status_error &&
        status_error != std::errc::no_such_file_or_directory) {
        ski_fs::report_error(status_error, "cannot inspect path");
        return NULL;
    }
    if (is_directory) {
        ski_fs::raise_error(
            "fs.is_dir", "path is a directory; recursive is required");
        return NULL;
    }
    const bool removed = fs::remove(path, error);
    if (error) {
        if (missing_ok && error == std::errc::no_such_file_or_directory)
            return newboolval(false);
        ski_fs::report_error(error, "cannot remove path");
        return NULL;
    }
    if (!removed && !missing_ok) {
        ski_fs::raise_error("fs.not_found", "path does not exist");
        return NULL;
    }
    return newboolval(removed);
}

struct value_t *fs_do_rename(const fs::path &source, const fs::path &target,
                             bool overwrite) {
    std::error_code error;
    const bool target_exists = fs::exists(target, error);
    if (error) {
        ski_fs::report_error(error, "cannot inspect target");
        return NULL;
    }
    if (target_exists && !overwrite) {
        ski_fs::raise_error("fs.already_exists", "target already exists");
        return NULL;
    }
    if (target_exists && overwrite) {
        std::error_code remove_error;
        const bool is_directory = fs::is_directory(target, remove_error);
        if (remove_error)
            ski_fs::report_error(remove_error, "cannot inspect target");
        if (is_directory)
            fs::remove_all(target, remove_error);
        else
            fs::remove(target, remove_error);
        if (remove_error) {
            ski_fs::report_error(remove_error, "cannot replace target");
            return NULL;
        }
    }
    fs::rename(source, target, error);
    if (error) {
        ski_fs::report_error(error, "cannot rename path");
        return NULL;
    }
    return newnull();
}

struct value_t *fs_do_stat(const fs::path &path, bool follow_symlinks) {
    std::error_code error;
    const fs::file_status status = follow_symlinks
                                       ? fs::status(path, error)
                                       : fs::symlink_status(path, error);
    if (error) {
        ski_fs::report_error(error, "cannot inspect path");
        return NULL;
    }
    if (!fs::exists(status)) {
        ski_fs::raise_error("fs.not_found", "path does not exist");
        return NULL;
    }

    const char *kind = "Other";
    if (fs::is_regular_file(status))
        kind = "File";
    else if (fs::is_directory(status))
        kind = "Dir";

    long long size = 0;
    if (fs::is_regular_file(status)) {
        const std::uintmax_t bytes = fs::file_size(path, error);
        if (error) {
            ski_fs::report_error(error, "cannot read file size");
            return NULL;
        }
        size = (long long)bytes;
    }

    const fs::file_time_type file_time = fs::last_write_time(path, error);
    if (error) {
        ski_fs::report_error(error, "cannot read modification time");
        return NULL;
    }
    const auto system_time =
        std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            file_time - fs::file_time_type::clock::now() +
            std::chrono::system_clock::now());
    const long long mtime_ns =
        (long long)std::chrono::duration_cast<std::chrono::nanoseconds>(
            system_time.time_since_epoch())
            .count();

    struct dict_value_t *result = newdictval();
    value_t *kind_value =
        builtin_enum_value("std.fs", "FileKind", kind);
    if (!kind_value) {
        freeval((value_t *)result);
        yyerror("std.fs.FileKind is not registered");
        return NULL;
    }
    result->payload->items.push_back(std::make_pair(
        newstrval("kind"), kind_value));
    result->payload->items.push_back(std::make_pair(
        newstrval("size"), newintval(size)));
    result->payload->items.push_back(std::make_pair(
        newstrval("mtime_ns"), newintval(mtime_ns)));
    return (struct value_t *)result;
}

struct value_t *fs_do_copy(const fs::path &source, const fs::path &target,
                           bool recursive, bool overwrite) {
    std::error_code error;
    const fs::file_status status = fs::symlink_status(source, error);
    if (error) {
        ski_fs::report_error(error, "cannot inspect source");
        return NULL;
    }
    if (!fs::exists(status)) {
        ski_fs::raise_error("fs.not_found", "source does not exist");
        return NULL;
    }

    long long total = 0;
    if (fs::is_directory(status)) {
        if (!recursive) {
            ski_fs::raise_error("fs.is_dir",
                                  "source is a directory; recursive is required");
            return NULL;
        }
        const bool target_exists = fs::exists(target, error);
        if (error) {
            ski_fs::report_error(error, "cannot inspect destination");
            return NULL;
        }
        if (target_exists) {
            if (!overwrite) {
                ski_fs::raise_error("fs.already_exists",
                                      "destination already exists");
                return NULL;
            }
            std::error_code remove_error;
            fs::remove_all(target, remove_error);
            if (remove_error) {
                ski_fs::report_error(remove_error,
                                       "cannot replace destination");
                return NULL;
            }
        }
        fs::create_directories(target, error);
        if (error) {
            ski_fs::report_error(error, "cannot create destination");
            return NULL;
        }

        fs::recursive_directory_iterator it(source, error), end;
        while (!error && it != end) {
            std::error_code entry_error;
            const fs::file_status entry_status = it->symlink_status(entry_error);
            if (!entry_error && fs::is_regular_file(entry_status)) {
                const fs::path destination =
                    target / it->path().lexically_relative(source);
                fs::create_directories(destination.parent_path(), error);
                if (!error) {
                    fs::copy_file(
                        it->path(), destination,
                        overwrite ? fs::copy_options::overwrite_existing
                                  : fs::copy_options::none,
                        error);
                }
                if (!error) {
                    const std::uintmax_t bytes = fs::file_size(it->path(), error);
                    if (!error)
                        total += (long long)bytes;
                }
            }
            if (!error)
                it.increment(error);
        }
        if (error) {
            ski_fs::report_error(error, "cannot copy directory");
            return NULL;
        }
        return newintval(total);
    }

    if (!fs::is_regular_file(status)) {
        ski_fs::raise_error("fs.invalid_path", "unsupported source type");
        return NULL;
    }

    fs::path destination = target;
    std::error_code target_error;
    if (fs::is_directory(destination, target_error))
        destination /= source.filename();
    if (target_error &&
        target_error != std::errc::no_such_file_or_directory) {
        ski_fs::report_error(target_error, "cannot inspect destination");
        return NULL;
    }
    target_error.clear();
    const bool destination_exists = fs::exists(destination, target_error);
    if (target_error) {
        ski_fs::report_error(target_error, "cannot inspect destination");
        return NULL;
    }
    if (destination_exists && !overwrite) {
        ski_fs::raise_error("fs.already_exists", "destination already exists");
        return NULL;
    }
    fs::copy_file(source, destination,
                  overwrite ? fs::copy_options::overwrite_existing
                            : fs::copy_options::none,
                  error);
    if (error) {
        ski_fs::report_error(error, "cannot copy file");
        return NULL;
    }
    const std::uintmax_t bytes = fs::file_size(source, error);
    if (error) {
        ski_fs::report_error(error, "cannot read file size");
        return NULL;
    }
    total = (long long)bytes;
    return newintval(total);
}

struct value_t *fs_do_glob(const fs::path &pattern, bool recursive) {
    std::vector<std::string> parts;
    for (const fs::path &part : pattern)
        parts.push_back(path_text(part));
    std::size_t first_wildcard = parts.size();
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (has_wildcard(parts[i])) {
            first_wildcard = i;
            break;
        }
    }

    std::vector<std::string> matches;
    if (first_wildcard == parts.size()) {
        std::error_code error;
        if (fs::exists(pattern, error))
            matches.push_back(path_text(pattern));
        std::sort(matches.begin(), matches.end());
        return make_string_list(matches);
    }

    std::vector<std::string> wildcards(parts.begin() + first_wildcard,
                                      parts.end());
    bool has_recursive_wildcard = false;
    for (const std::string &part : wildcards) {
        if (part == "**")
            has_recursive_wildcard = true;
    }
    if (has_recursive_wildcard && !recursive) {
        ski_fs::raise_error("fs.invalid_option",
                              "recursive wildcard requires the recursive option");
        return NULL;
    }

    fs::path base;
    for (std::size_t i = 0; i < first_wildcard; ++i) {
        if (parts[i] == "/")
            base = text_path("/");
        else
            base /= text_path(parts[i]);
    }
    if (base.empty())
        base = text_path(".");

    std::error_code error;
    if (!fs::is_directory(base, error) || error)
        return make_string_list(matches);

    fs::recursive_directory_iterator it(base, error), end;
    while (!error && it != end) {
        const fs::path relative = it->path().lexically_relative(base);
        std::vector<std::string> entry_parts;
        for (const fs::path &part : relative) {
            const std::string name = path_text(part);
            if (!name.empty() && name != ".")
                entry_parts.push_back(name);
        }
        if (match_components(wildcards, 0, entry_parts, 0))
            matches.push_back(path_text(it->path()));
        it.increment(error);
    }
    std::sort(matches.begin(), matches.end());
    return make_string_list(matches);
}

struct value_t *fs_do_which(const std::string &name) {
    if (name.empty())
        return newnull();
    const fs::path direct = text_path(name);
    if (direct.has_parent_path()) {
        const fs::path resolved = resolved_path(name);
        if (is_executable_file(resolved))
            return newstrval(path_text(resolved).c_str());
        return newnull();
    }

    std::string path_env;
    if (!thread_env_get("PATH", path_env))
        return newnull();
    std::vector<std::string> extensions;
#if defined(_WIN32)
    if (direct.has_extension()) {
        extensions.push_back("");
    } else {
        std::string pathext;
        if (!thread_env_get("PATHEXT", pathext) || pathext.empty())
            pathext = ".COM;.EXE;.BAT;.CMD";
        extensions = split_path_list(pathext, ';');
        extensions.push_back("");
    }
    const char separator = ';';
#else
    extensions.push_back("");
    const char separator = ':';
#endif
    for (const std::string &dir : split_path_list(path_env, separator)) {
        const fs::path base =
            dir.empty() ? text_path(".") : text_path(dir);
        for (const std::string &extension : extensions) {
            const fs::path candidate = base / (name + extension);
            const fs::path resolved = resolved_path(path_text(candidate));
            if (is_executable_file(resolved))
                return newstrval(path_text(resolved).c_str());
        }
    }
    return newnull();
}

bool normalize_prefix(const std::string &prefix, std::string &out) {
    out = prefix.empty() ? "ski-" : prefix;
    if (out.find('/') != std::string::npos ||
        out.find('\\') != std::string::npos) {
        ski_fs::raise_error("fs.invalid_path",
                              "prefix must not contain path separators");
        return false;
    }
    return true;
}

struct value_t *fs_do_mkdtemp(const std::string &prefix) {
    std::string temp_base;
    fs::path base;
    if (thread_env_get("TMPDIR", temp_base) && !temp_base.empty())
        base = resolved_path(temp_base);
    else if (thread_env_get("TMP", temp_base) && !temp_base.empty())
        base = resolved_path(temp_base);
    else if (thread_env_get("TEMP", temp_base) && !temp_base.empty())
        base = resolved_path(temp_base);
    else {
        std::error_code error;
        const fs::path system_temp = fs::temp_directory_path(error);
        if (error) {
            ski_fs::report_error(error, "cannot find temporary directory");
            return NULL;
        }
        base = resolved_path(path_text(system_temp));
    }

    for (int attempt = 0; attempt < 100; ++attempt) {
        const fs::path candidate = base / (prefix + unique_suffix());
        std::error_code create_error;
        if (fs::create_directory(candidate, create_error))
            return newstrval(path_text(candidate).c_str());
        if (create_error && create_error != std::errc::file_exists) {
            ski_fs::report_error(create_error,
                                   "cannot create temporary directory");
            return NULL;
        }
    }
    ski_fs::raise_error("fs.already_exists",
                          "cannot create a unique temporary directory");
    return NULL;
}

}  // namespace

struct value_t *call_fs_extra_builtin(
    int functype, const std::vector<struct value_t *> &args) {
    switch (functype) {
        case B_fs_listdir: {
            std::string text;
            bool absolute = false;
            bool sorted = true;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 1, 2) ||
                !ski_fs::require_string(args[0], "path", text) ||
                !ski_fs::get_options_arg(args, 1, options,
                                           "std.fs.listdir") ||
                !ski_fs::option_bool(options, "absolute", false, absolute,
                                       "std.fs.listdir") ||
                !ski_fs::option_bool(options, "sorted", true, sorted,
                                       "std.fs.listdir") ||
                !ski_fs::validate_options(options, "std.fs.listdir",
                                            {"absolute", "sorted"}))
                return NULL;
            return fs_do_listdir(resolved_path(text), absolute, sorted);
        }
        case B_fs_mkdir: {
            std::string text;
            bool recursive = false;
            bool exist_ok = true;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 1, 2) ||
                !ski_fs::require_string(args[0], "path", text) ||
                !ski_fs::get_options_arg(args, 1, options, "std.fs.mkdir") ||
                !ski_fs::option_bool(options, "recursive", false, recursive,
                                       "std.fs.mkdir") ||
                !ski_fs::option_bool(options, "exist_ok", true, exist_ok,
                                       "std.fs.mkdir") ||
                !ski_fs::validate_options(options, "std.fs.mkdir",
                                            {"recursive", "exist_ok"}))
                return NULL;
            return fs_do_mkdir(resolved_path(text), recursive, exist_ok);
        }
        case B_fs_remove: {
            std::string text;
            bool recursive = false;
            bool missing_ok = false;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 1, 2) ||
                !ski_fs::require_string(args[0], "path", text) ||
                !ski_fs::get_options_arg(args, 1, options, "std.fs.remove") ||
                !ski_fs::option_bool(options, "recursive", false, recursive,
                                       "std.fs.remove") ||
                !ski_fs::option_bool(options, "missing_ok", false,
                                       missing_ok, "std.fs.remove") ||
                !ski_fs::validate_options(options, "std.fs.remove",
                                            {"recursive", "missing_ok"}))
                return NULL;
            return fs_do_remove(resolved_path(text), recursive, missing_ok);
        }
        case B_fs_rename: {
            std::string source_text;
            std::string target_text;
            bool overwrite = false;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 2, 3) ||
                !ski_fs::require_string(args[0], "source path",
                                          source_text) ||
                !ski_fs::require_string(args[1], "target path",
                                          target_text) ||
                !ski_fs::get_options_arg(args, 2, options, "std.fs.rename") ||
                !ski_fs::option_bool(options, "overwrite", false, overwrite,
                                       "std.fs.rename") ||
                !ski_fs::validate_options(options, "std.fs.rename",
                                            {"overwrite"}))
                return NULL;
            return fs_do_rename(resolved_path(source_text),
                                resolved_path(target_text), overwrite);
        }
        case B_fs_stat: {
            std::string text;
            bool follow_symlinks = true;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 1, 2) ||
                !ski_fs::require_string(args[0], "path", text) ||
                !ski_fs::get_options_arg(args, 1, options, "std.fs.stat") ||
                !ski_fs::option_bool(options, "follow_symlinks", true,
                                       follow_symlinks, "std.fs.stat") ||
                !ski_fs::validate_options(options, "std.fs.stat",
                                            {"follow_symlinks"}))
                return NULL;
            return fs_do_stat(resolved_path(text), follow_symlinks);
        }
        case B_fs_cwd: {
            if (!args.empty()) {
                yyerror("std.fs.cwd expects 0 arguments, got %d",
                        (int)args.size());
                return NULL;
            }
            const std::string cwd = thread_cwd();
            if (cwd.empty()) {
                yyerror("std.fs.cwd: cannot read working directory");
                return NULL;
            }
            return newstrval(cwd.c_str());
        }
        case B_fs_chdir: {
            if (args.size() != 1) {
                yyerror("std.fs.chdir expects 1 argument, got %d",
                        (int)args.size());
                return NULL;
            }
            if (!require_string("std.fs.chdir", args[0], "a path"))
                return NULL;
            std::string chdir_error;
            if (!thread_chdir(
                    ((struct string_value_t *)args[0])->value,
                    chdir_error)) {
                yyerror("std.fs.chdir: %s", chdir_error.c_str());
                return NULL;
            }
            return newnull();
        }
        case B_fs_copy: {
            std::string source_text;
            std::string target_text;
            bool recursive = false;
            bool overwrite = false;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 2, 3) ||
                !ski_fs::require_string(args[0], "source path",
                                          source_text) ||
                !ski_fs::require_string(args[1], "target path",
                                          target_text) ||
                !ski_fs::get_options_arg(args, 2, options, "std.fs.copy") ||
                !ski_fs::option_bool(options, "recursive", false, recursive,
                                       "std.fs.copy") ||
                !ski_fs::option_bool(options, "overwrite", false, overwrite,
                                       "std.fs.copy") ||
                !ski_fs::validate_options(options, "std.fs.copy",
                                            {"recursive", "overwrite"}))
                return NULL;
            return fs_do_copy(resolved_path(source_text),
                              resolved_path(target_text), recursive,
                              overwrite);
        }
        case B_fs_which: {
            std::string name;
            if (!ski_fs::check_arg_count(args, 1, 1) ||
                !ski_fs::require_string(args[0], "name", name))
                return NULL;
            return fs_do_which(name);
        }
        case B_fs_glob: {
            std::string text;
            bool recursive = false;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 1, 2) ||
                !ski_fs::require_string(args[0], "pattern", text) ||
                !ski_fs::get_options_arg(args, 1, options, "std.fs.glob") ||
                !ski_fs::option_bool(options, "recursive", false, recursive,
                                       "std.fs.glob") ||
                !ski_fs::validate_options(options, "std.fs.glob",
                                            {"recursive"}))
                return NULL;
            return fs_do_glob(resolved_path(text), recursive);
        }
        case B_fs_mkdtemp: {
            std::string prefix = "ski-";
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 0, 1) ||
                !ski_fs::get_options_arg(args, 0, options,
                                           "std.fs.mkdtemp") ||
                !ski_fs::option_string(options, "prefix", "ski-", prefix,
                                         "std.fs.mkdtemp") ||
                !ski_fs::validate_options(options, "std.fs.mkdtemp",
                                            {"prefix"}))
                return NULL;
            if (!normalize_prefix(prefix, prefix))
                return NULL;
            return fs_do_mkdtemp(prefix);
        }
        case B_fs_stat_async: {
            std::string text;
            bool follow_symlinks = true;
            long long timeout_ms = 0;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 1, 2) ||
                !ski_fs::require_string(args[0], "path", text) ||
                !ski_fs::get_options_arg(args, 1, options,
                                           "std.fs.stat_async") ||
                !ski_fs::option_bool(options, "follow_symlinks", true,
                                       follow_symlinks, "std.fs.stat_async") ||
                !ski_fs::timeout_option(options, timeout_ms,
                                          "std.fs.stat_async") ||
                !ski_fs::validate_options(options, "std.fs.stat_async",
                                            {"follow_symlinks", "timeout_ms"}))
                return NULL;
            const fs::path path = resolved_path(text);
            return ski_fs::spawn_task(
                [path, follow_symlinks]() -> struct value_t * {
                    return fs_do_stat(path, follow_symlinks);
                });
        }
        case B_fs_listdir_async: {
            std::string text;
            bool absolute = false;
            bool sorted = true;
            long long timeout_ms = 0;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 1, 2) ||
                !ski_fs::require_string(args[0], "path", text) ||
                !ski_fs::get_options_arg(args, 1, options,
                                           "std.fs.listdir_async") ||
                !ski_fs::option_bool(options, "absolute", false, absolute,
                                       "std.fs.listdir_async") ||
                !ski_fs::option_bool(options, "sorted", true, sorted,
                                       "std.fs.listdir_async") ||
                !ski_fs::timeout_option(options, timeout_ms,
                                          "std.fs.listdir_async") ||
                !ski_fs::validate_options(
                    options, "std.fs.listdir_async",
                    {"absolute", "sorted", "timeout_ms"}))
                return NULL;
            const fs::path directory = resolved_path(text);
            return ski_fs::spawn_task(
                [directory, absolute, sorted]() -> struct value_t * {
                    return fs_do_listdir(directory, absolute, sorted);
                });
        }
        case B_fs_mkdir_async: {
            std::string text;
            bool recursive = false;
            bool exist_ok = true;
            long long timeout_ms = 0;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 1, 2) ||
                !ski_fs::require_string(args[0], "path", text) ||
                !ski_fs::get_options_arg(args, 1, options,
                                           "std.fs.mkdir_async") ||
                !ski_fs::option_bool(options, "recursive", false, recursive,
                                       "std.fs.mkdir_async") ||
                !ski_fs::option_bool(options, "exist_ok", true, exist_ok,
                                       "std.fs.mkdir_async") ||
                !ski_fs::timeout_option(options, timeout_ms,
                                          "std.fs.mkdir_async") ||
                !ski_fs::validate_options(
                    options, "std.fs.mkdir_async",
                    {"recursive", "exist_ok", "timeout_ms"}))
                return NULL;
            const fs::path path = resolved_path(text);
            return ski_fs::spawn_task(
                [path, recursive, exist_ok]() -> struct value_t * {
                    return fs_do_mkdir(path, recursive, exist_ok);
                });
        }
        case B_fs_remove_async: {
            std::string text;
            bool recursive = false;
            bool missing_ok = false;
            long long timeout_ms = 0;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 1, 2) ||
                !ski_fs::require_string(args[0], "path", text) ||
                !ski_fs::get_options_arg(args, 1, options,
                                           "std.fs.remove_async") ||
                !ski_fs::option_bool(options, "recursive", false, recursive,
                                       "std.fs.remove_async") ||
                !ski_fs::option_bool(options, "missing_ok", false,
                                       missing_ok, "std.fs.remove_async") ||
                !ski_fs::timeout_option(options, timeout_ms,
                                          "std.fs.remove_async") ||
                !ski_fs::validate_options(
                    options, "std.fs.remove_async",
                    {"recursive", "missing_ok", "timeout_ms"}))
                return NULL;
            const fs::path path = resolved_path(text);
            return ski_fs::spawn_task(
                [path, recursive, missing_ok]() -> struct value_t * {
                    return fs_do_remove(path, recursive, missing_ok);
                });
        }
        case B_fs_rename_async: {
            std::string source_text;
            std::string target_text;
            bool overwrite = false;
            long long timeout_ms = 0;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 2, 3) ||
                !ski_fs::require_string(args[0], "source path",
                                          source_text) ||
                !ski_fs::require_string(args[1], "target path",
                                          target_text) ||
                !ski_fs::get_options_arg(args, 2, options,
                                           "std.fs.rename_async") ||
                !ski_fs::option_bool(options, "overwrite", false, overwrite,
                                       "std.fs.rename_async") ||
                !ski_fs::timeout_option(options, timeout_ms,
                                          "std.fs.rename_async") ||
                !ski_fs::validate_options(options, "std.fs.rename_async",
                                            {"overwrite", "timeout_ms"}))
                return NULL;
            const fs::path source = resolved_path(source_text);
            const fs::path target = resolved_path(target_text);
            return ski_fs::spawn_task(
                [source, target, overwrite]() -> struct value_t * {
                    return fs_do_rename(source, target, overwrite);
                });
        }
        case B_fs_copy_async: {
            std::string source_text;
            std::string target_text;
            bool recursive = false;
            bool overwrite = false;
            long long timeout_ms = 0;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 2, 3) ||
                !ski_fs::require_string(args[0], "source path",
                                          source_text) ||
                !ski_fs::require_string(args[1], "target path",
                                          target_text) ||
                !ski_fs::get_options_arg(args, 2, options,
                                           "std.fs.copy_async") ||
                !ski_fs::option_bool(options, "recursive", false, recursive,
                                       "std.fs.copy_async") ||
                !ski_fs::option_bool(options, "overwrite", false, overwrite,
                                       "std.fs.copy_async") ||
                !ski_fs::timeout_option(options, timeout_ms,
                                          "std.fs.copy_async") ||
                !ski_fs::validate_options(
                    options, "std.fs.copy_async",
                    {"recursive", "overwrite", "timeout_ms"}))
                return NULL;
            const fs::path source = resolved_path(source_text);
            const fs::path target = resolved_path(target_text);
            return ski_fs::spawn_task(
                [source, target, recursive, overwrite]() -> struct value_t * {
                    return fs_do_copy(source, target, recursive, overwrite);
                });
        }
        case B_fs_glob_async: {
            std::string text;
            bool recursive = false;
            long long timeout_ms = 0;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 1, 2) ||
                !ski_fs::require_string(args[0], "pattern", text) ||
                !ski_fs::get_options_arg(args, 1, options,
                                           "std.fs.glob_async") ||
                !ski_fs::option_bool(options, "recursive", false, recursive,
                                       "std.fs.glob_async") ||
                !ski_fs::timeout_option(options, timeout_ms,
                                          "std.fs.glob_async") ||
                !ski_fs::validate_options(options, "std.fs.glob_async",
                                            {"recursive", "timeout_ms"}))
                return NULL;
            const fs::path pattern = resolved_path(text);
            return ski_fs::spawn_task(
                [pattern, recursive]() -> struct value_t * {
                    return fs_do_glob(pattern, recursive);
                });
        }
        case B_fs_which_async: {
            std::string name;
            long long timeout_ms = 0;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 1, 2) ||
                !ski_fs::require_string(args[0], "name", name) ||
                !ski_fs::get_options_arg(args, 1, options,
                                           "std.fs.which_async") ||
                !ski_fs::timeout_option(options, timeout_ms,
                                          "std.fs.which_async") ||
                !ski_fs::validate_options(options, "std.fs.which_async",
                                            {"timeout_ms"}))
                return NULL;
            return ski_fs::spawn_task(
                [name]() -> struct value_t * { return fs_do_which(name); });
        }
        case B_fs_mkdtemp_async: {
            std::string prefix = "ski-";
            long long timeout_ms = 0;
            struct value_t *options = NULL;
            if (!ski_fs::check_arg_count(args, 0, 1) ||
                !ski_fs::get_options_arg(args, 0, options,
                                           "std.fs.mkdtemp_async") ||
                !ski_fs::option_string(options, "prefix", "ski-", prefix,
                                         "std.fs.mkdtemp_async") ||
                !ski_fs::timeout_option(options, timeout_ms,
                                          "std.fs.mkdtemp_async") ||
                !ski_fs::validate_options(options, "std.fs.mkdtemp_async",
                                            {"prefix", "timeout_ms"}))
                return NULL;
            if (!normalize_prefix(prefix, prefix))
                return NULL;
            return ski_fs::spawn_task(
                [prefix]() -> struct value_t * {
                    return fs_do_mkdtemp(prefix);
                });
        }
        default:
            yyerror("unknown fs function");
            return NULL;
    }
}
