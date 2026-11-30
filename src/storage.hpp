#pragma once
#include "http.hpp"
// SDK 10.0.26100 references this alias outside its NTDDI version guard.
// Repeating SQLite's identical public typedef is valid C++ and also supports
// older SDKs that predate the alias. https://sqlite.org/c3ref/filename.html
typedef const char* sqlite3_filename;
#include <winsqlite/winsqlite3.h>
#include <bcrypt.h>
#include <initializer_list>
#include <vector>

namespace fd {
int64_t now();
std::string random_hex(size_t bytes);
std::string sha256(std::string_view input);
std::string sha256_file(const fs::path& path);
std::string password_hash(const std::string& password, const std::string& salt);
bool equal_secret(std::string_view a, std::string_view b);
bool valid_utf8(const std::string& text);
std::string path_utf8(const fs::path& path);

class Db {
    sqlite3* db = nullptr;
public:
    explicit Db(const fs::path& path);
    ~Db();
    Db(const Db&) = delete;
    Db& operator=(const Db&) = delete;
    Json::Array query(const std::string& sql, std::initializer_list<Json> args = {});
    int execute(const std::string& sql, std::initializer_list<Json> args = {});
    int64_t inserted_id() const { return sqlite3_last_insert_rowid(db); }
    void initialize();
};
class Transaction {
    Db& db;
    bool active = true;
public:
    explicit Transaction(Db& connection) : db(connection) { db.execute("BEGIN IMMEDIATE"); }
    ~Transaction() { if (active) { try { db.execute("ROLLBACK"); } catch (...) {} } }
    void commit() { db.execute("COMMIT"); active = false; }
};
}
