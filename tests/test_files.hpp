// Helpers of the C++ tests that make files: a temporary folder, and a raw SQLite connection
// for building and checking store files apart from the store's own code.

#pragma once

#include <doctest/doctest.h>
#include <sqlite3.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace test_files {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

/// The tests' temporary folder. In WebAssembly under Node.js on Windows, without its drive
/// letter: SQLite's file names must start with "/" there (it takes "C:/..." as a relative
/// name), and Node.js reads "/Users/..." on the current drive.
inline fs::path temp_root() {
    std::string root = MAPGLOBE_TEST_TEMP_DIR;
#ifdef __EMSCRIPTEN__
    if (root.size() > 2 && root[1] == ':') {
        root = root.substr(2);
    }
#endif
    return fs::path(root);
}

/// A fresh folder in the build tree for one test, removed afterwards (declare it before
/// the stores, so they close first).
class TempDir {
public:
    explicit TempDir(const std::string& name) : path_(temp_root() / name) {
        std::error_code ec;
        fs::remove_all(path_, ec);
        fs::create_directories(path_);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    const fs::path& path() const { return path_; }
    std::string file(const std::string& name) const { return (path_ / name).generic_string(); }

private:
    fs::path path_;
};

/// Another connection to a file, for building files by hand and checking them apart from
/// the store's own code.
class Db {
public:
    explicit Db(const std::string& path, bool create = false) {
        const int flags = create ? SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE : SQLITE_OPEN_READONLY;
        REQUIRE(sqlite3_open_v2(path.c_str(), &db_, flags, nullptr) == SQLITE_OK);
    }
    Db(const Db&) = delete;
    Db& operator=(const Db&) = delete;
    ~Db() { sqlite3_close_v2(db_); }

    void exec(const std::string& sql) {
        char* error = nullptr;
        const int rc = sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &error);
        const std::string message = error ? error : "";
        sqlite3_free(error);
        INFO(sql << ": " << message);
        REQUIRE(rc == SQLITE_OK);
    }
    /// Each row's columns as text, joined by "|".
    std::vector<std::string> rows(const std::string& sql) {
        sqlite3_stmt* s = nullptr;
        INFO(sql);
        REQUIRE(sqlite3_prepare_v2(db_, sql.c_str(), -1, &s, nullptr) == SQLITE_OK);
        std::vector<std::string> out;
        while (sqlite3_step(s) == SQLITE_ROW) {
            std::string row;
            for (int i = 0; i < sqlite3_column_count(s); ++i) {
                const unsigned char* t = sqlite3_column_text(s, i);
                row += (i ? "|" : "") + std::string(t ? reinterpret_cast<const char*>(t) : "NULL");
            }
            out.push_back(row);
        }
        sqlite3_finalize(s);
        return out;
    }
    std::string text(const std::string& sql) {
        const auto r = rows(sql);
        return r.empty() ? std::string("(none)") : r[0];
    }
    double number(const std::string& sql) {
        sqlite3_stmt* s = nullptr;
        REQUIRE(sqlite3_prepare_v2(db_, sql.c_str(), -1, &s, nullptr) == SQLITE_OK);
        REQUIRE(sqlite3_step(s) == SQLITE_ROW);
        const double value = sqlite3_column_double(s, 0);
        sqlite3_finalize(s);
        return value;
    }
    void insert_tile(const std::string& table, int z, int x, int y, const Bytes& data) {
        sqlite3_stmt* s = nullptr;
        const std::string sql = "INSERT INTO " + table +
                                " (zoom_level, tile_column, tile_row, tile_data) VALUES (?, ?, ?, ?)";
        REQUIRE(sqlite3_prepare_v2(db_, sql.c_str(), -1, &s, nullptr) == SQLITE_OK);
        sqlite3_bind_int(s, 1, z);
        sqlite3_bind_int(s, 2, x);
        sqlite3_bind_int(s, 3, y);
        sqlite3_bind_blob(s, 4, data.data(), static_cast<int>(data.size()), SQLITE_TRANSIENT);
        REQUIRE(sqlite3_step(s) == SQLITE_DONE);
        sqlite3_finalize(s);
    }

private:
    sqlite3* db_ = nullptr;
};

} // namespace test_files
