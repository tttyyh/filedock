#include "storage.hpp"
#include <array>
#include <chrono>
#include <fstream>
#include <stdexcept>

namespace fd {
namespace {
void check(NTSTATUS status) { if (status < 0) throw std::runtime_error("Windows cryptography failed"); }
std::string to_hex(const unsigned char* bytes, size_t length) {
    constexpr char digits[] = "0123456789abcdef"; std::string out; out.reserve(length * 2);
    for (size_t i = 0; i < length; ++i) { out += digits[bytes[i] >> 4]; out += digits[bytes[i] & 15]; } return out;
}
struct Algorithm {
    BCRYPT_ALG_HANDLE handle = nullptr;
    explicit Algorithm(ULONG flags = 0) { check(BCryptOpenAlgorithmProvider(&handle, BCRYPT_SHA256_ALGORITHM, nullptr, flags)); }
    ~Algorithm() { if (handle) BCryptCloseAlgorithmProvider(handle, 0); }
};
struct Hasher {
    Algorithm alg;
    BCRYPT_HASH_HANDLE handle = nullptr;
    Hasher() { check(BCryptCreateHash(alg.handle, &handle, nullptr, 0, nullptr, 0, 0)); }
    ~Hasher() { if (handle) BCryptDestroyHash(handle); }
    void update(const char* data, size_t size) { check(BCryptHashData(handle, reinterpret_cast<PUCHAR>(const_cast<char*>(data)), ULONG(size), 0)); }
    std::string finish() { unsigned char out[32]; check(BCryptFinishHash(handle, out, sizeof(out), 0)); return to_hex(out, sizeof(out)); }
};
class Statement {
public:
    sqlite3_stmt* statement = nullptr;
    Statement(sqlite3* db, const std::string& sql, std::initializer_list<Json> args) {
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
        int index = 1;
        for (auto& arg : args) {
            int result;
            if (arg.is_int()) result = sqlite3_bind_int64(statement, index, arg.integer());
            else if (arg.is_string()) { auto& str = std::get<std::string>(arg.value); result = sqlite3_bind_text(statement, index, str.data(), int(str.size()), SQLITE_TRANSIENT); }
            else result = sqlite3_bind_null(statement, index);
            if (result != SQLITE_OK) { sqlite3_finalize(statement); statement = nullptr; throw std::runtime_error("SQLite bind failed"); }
            ++index;
        }
    }
    ~Statement() { sqlite3_finalize(statement); }
};
}
int64_t now() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
std::string path_utf8(const fs::path& path) { return path.u8string(); }
bool valid_utf8(const std::string& text) { return text.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), nullptr, 0) > 0; }
std::string random_hex(size_t bytes) {
    std::vector<unsigned char> data(bytes); check(BCryptGenRandom(nullptr, data.data(), ULONG(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG)); return to_hex(data.data(), data.size());
}
std::string sha256(std::string_view input) { Hasher h; h.update(input.data(), input.size()); return h.finish(); }
std::string sha256_file(const fs::path& path) {
    std::ifstream file(path, std::ios::binary); if (!file) throw std::runtime_error("Cannot read file for SHA-256");
    Hasher h; std::array<char, 65536> buffer;
    while (file) { file.read(buffer.data(), buffer.size()); if (file.gcount()) h.update(buffer.data(), size_t(file.gcount())); }
    if (!file.eof()) throw std::runtime_error("File read failed"); return h.finish();
}
std::string password_hash(const std::string& password, const std::string& salt) {
    Algorithm alg(BCRYPT_ALG_HANDLE_HMAC_FLAG); unsigned char result[32];
    check(BCryptDeriveKeyPBKDF2(alg.handle, reinterpret_cast<PUCHAR>(const_cast<char*>(password.data())), ULONG(password.size()), reinterpret_cast<PUCHAR>(const_cast<char*>(salt.data())), ULONG(salt.size()), 210000, result, sizeof(result), 0));
    return to_hex(result, sizeof(result));
}
bool equal_secret(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false; volatile unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff = diff | (a[i] ^ b[i]); return diff == 0;
}
Db::Db(const fs::path& path) {
    if (sqlite3_open_v2(path_utf8(path).c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db); db = nullptr; throw std::runtime_error("Cannot open database");
    }
    try {
        sqlite3_busy_timeout(db, 5000);
        execute("PRAGMA foreign_keys=ON");
        execute("PRAGMA synchronous=FULL");
    } catch (...) {
        sqlite3_close(db); db = nullptr; throw;
    }
}
Db::~Db() { if (db) sqlite3_close(db); }
Json::Array Db::query(const std::string& sql, std::initializer_list<Json> args) {
    Statement statement(db, sql, args); Json::Array rows;
    int result;
    while ((result = sqlite3_step(statement.statement)) == SQLITE_ROW) {
        Json::Object row;
        for (int i = 0; i < sqlite3_column_count(statement.statement); ++i) {
            auto name = sqlite3_column_name(statement.statement, i); auto type = sqlite3_column_type(statement.statement, i);
            if (type == SQLITE_INTEGER) row[name] = int64_t(sqlite3_column_int64(statement.statement, i));
            else if (type == SQLITE_NULL) row[name] = Json();
            else { auto bytes = sqlite3_column_text(statement.statement, i); row[name] = std::string(reinterpret_cast<const char*>(bytes), sqlite3_column_bytes(statement.statement, i)); }
        }
        rows.emplace_back(std::move(row));
    }
    if (result != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db)); return rows;
}
int Db::execute(const std::string& sql, std::initializer_list<Json> args) { query(sql, args); return sqlite3_changes(db); }
void Db::initialize() {
    auto version = query("PRAGMA user_version")[0].at("user_version").integer();
    if (version > 2) throw std::runtime_error("Database schema is newer than this FileDock version");
    execute("PRAGMA journal_mode=WAL");
    Transaction migration(*this);
    execute("CREATE TABLE IF NOT EXISTS users(id INTEGER PRIMARY KEY,username TEXT NOT NULL UNIQUE,salt TEXT NOT NULL,password_hash TEXT NOT NULL,created_at INTEGER NOT NULL)");
    execute("CREATE TABLE IF NOT EXISTS sessions(token_hash TEXT PRIMARY KEY,user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,expires_at INTEGER NOT NULL)");
    execute("CREATE TABLE IF NOT EXISTS files(id TEXT PRIMARY KEY,user_id INTEGER NOT NULL REFERENCES users(id),name TEXT NOT NULL,size INTEGER NOT NULL CHECK(size>=0),sha256 TEXT NOT NULL,created_at INTEGER NOT NULL)");
    execute("CREATE TABLE IF NOT EXISTS uploads(id TEXT PRIMARY KEY,user_id INTEGER NOT NULL REFERENCES users(id),name TEXT NOT NULL,size INTEGER NOT NULL CHECK(size>=0),sha256 TEXT NOT NULL,offset INTEGER NOT NULL DEFAULT 0,completed INTEGER NOT NULL DEFAULT 0,created_at INTEGER NOT NULL,updated_at INTEGER NOT NULL)");
    execute("CREATE TABLE IF NOT EXISTS shares(id TEXT PRIMARY KEY,token_hash TEXT UNIQUE NOT NULL,file_id TEXT NOT NULL REFERENCES files(id) ON DELETE CASCADE,user_id INTEGER NOT NULL REFERENCES users(id),expires_at INTEGER NOT NULL,created_at INTEGER NOT NULL)");
    execute("CREATE TABLE IF NOT EXISTS audit(id INTEGER PRIMARY KEY,user_id INTEGER NOT NULL REFERENCES users(id),action TEXT NOT NULL,detail TEXT NOT NULL,created_at INTEGER NOT NULL)");
    bool has_deleted_at = false;
    for (auto& column : query("PRAGMA table_info(files)"))
        if (column.at("name").str() == "deleted_at") has_deleted_at = true;
    if (!has_deleted_at) execute("ALTER TABLE files ADD COLUMN deleted_at INTEGER");
    execute("CREATE INDEX IF NOT EXISTS files_trash_owner ON files(user_id,deleted_at)");
    execute("CREATE INDEX IF NOT EXISTS files_owner ON files(user_id,created_at)");
    execute("CREATE INDEX IF NOT EXISTS uploads_owner ON uploads(user_id,completed)");
    execute("CREATE INDEX IF NOT EXISTS audit_owner ON audit(user_id,id)");
    execute("DELETE FROM sessions WHERE expires_at<=?", {now()});
    execute("DELETE FROM shares WHERE expires_at<=?", {now()});
    execute("PRAGMA user_version=2");
    migration.commit();
}
}
