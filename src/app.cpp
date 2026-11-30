#include "app.hpp"
#include <array>
#include <charconv>
#include <fstream>
#include <iostream>
#include <mutex>
#include <regex>
#include <sstream>
#include <vector>

namespace fd {
bool hex_id(const std::string& s, size_t size = 32) {
    return s.size() == size && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}
Json parse_body(const Request& req) {
    if (req.body.size() > 16384) throw ApiError(413, "JSON 请求过大");
    auto type = req.header("content-type");
    if (type != "application/json" && type.substr(0, 17) != "application/json;") throw ApiError(400, "请使用 application/json");
    try {
        if (!valid_utf8(req.body)) throw std::runtime_error("Invalid UTF-8");
        auto value = Json::parse(req.body);
        if (!value.is_object()) throw std::runtime_error("Expected object");
        return value;
    } catch (const std::exception&) { throw ApiError(400, "JSON 格式无效"); }
}
std::string field(const Json& obj, const std::string& name) {
    try { return obj.at(name).str(); } catch (...) { throw ApiError(400, "字段 " + name + " 必须是字符串"); }
}
int64_t number(const Json& obj, const std::string& name) {
    try { return obj.at(name).integer(); } catch (...) { throw ApiError(400, "字段 " + name + " 必须是整数"); }
}
void valid_name(const std::string& name) {
    if (name.empty() || name.size() > 240 || !valid_utf8(name) || name == "." || name == "..")
        throw ApiError(400, "文件名须为 1–240 字节的有效文本");
    for (unsigned char c : name) if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':')
        throw ApiError(400, "文件名不能包含路径分隔符或控制字符");
}
std::vector<std::string> parts(const std::string& path) {
    std::vector<std::string> out; size_t start = 1;
    while (start < path.size()) { auto end = path.find('/', start); out.push_back(path.substr(start, end == std::string::npos ? end : end - start)); if (end == std::string::npos) break; start = end + 1; }
    return out;
}
std::string cookie_token(const Request& req) {
    auto cookie = req.header("cookie"); size_t pos = 0;
    while (pos < cookie.size()) {
        while (pos < cookie.size() && cookie[pos] == ' ') ++pos;
        auto end = cookie.find(';', pos); auto part = cookie.substr(pos, end == std::string::npos ? end : end - pos);
        if (part.substr(0, 9) == "fd_token=") return part.substr(9);
        if (end == std::string::npos) break; pos = end + 1;
    }
    return "";
}
void audit(Db& db, int64_t uid, const std::string& action, const std::string& detail) {
    db.execute("INSERT INTO audit(user_id,action,detail,created_at) VALUES(?,?,?,?)", {uid, action, detail, now()});
}
Json file_by_id(Db& db, int64_t uid, const std::string& id) {
    auto rows = db.query("SELECT id,name,size,sha256,created_at FROM files WHERE id=? AND user_id=? AND deleted_at IS NULL", {id, uid});
    if (rows.empty()) throw ApiError(404, "文件不存在或无权访问"); return rows[0];
}
Json file_record(Db& db, int64_t uid, const std::string& id) {
    auto rows = db.query("SELECT id,name,size,sha256,created_at,deleted_at FROM files WHERE id=? AND user_id=?", {id, uid});
    if (rows.empty()) throw ApiError(404, "资料不存在或无权访问");
    return rows[0];
}
Json upload_by_id(Db& db, int64_t uid, const std::string& id) {
    auto rows = db.query("SELECT id,name,size,sha256,offset,completed,created_at,updated_at FROM uploads WHERE id=? AND user_id=?", {id, uid});
    if (rows.empty()) throw ApiError(404, "上传任务不存在或无权访问"); return rows[0];
}
class App::Impl {
    Config config;
    std::array<std::mutex, 64> file_locks;
    std::mutex login_mutex;
    int64_t rate_window = 0; int rate_count = 0;
    std::atomic<int64_t> request_count{0};
    fs::path database() const { return config.data / "filedock.sqlite3"; }
    fs::path partial(const std::string& id) const { return config.data / "uploads" / (id + ".part"); }
    fs::path blob(const std::string& id) const { return config.data / "blobs" / id; }
    std::mutex& file_lock(const std::string& id) { return file_locks[std::hash<std::string>{}(id) % file_locks.size()]; }
    void rate_limit() {
        std::lock_guard lock(login_mutex);
        if (now() - rate_window >= 60) { rate_window = now(); rate_count = 0; }
        if (++rate_count > 30) throw ApiError(429, "登录或注册尝试过于频繁，请一分钟后重试");
    }
    void guard(const Request& req) const {
        auto suffix = ":" + std::to_string(config.port);
        auto host = req.header("host");
        if (host != "127.0.0.1" + suffix && host != "localhost" + suffix)
            throw ApiError(403, "仅接受本机地址访问");
        if (req.method != "GET" && req.method != "HEAD") {
            auto origin = req.header("origin");
            if (!origin.empty() && origin != "http://127.0.0.1" + suffix && origin != "http://localhost" + suffix)
                throw ApiError(403, "请求来源不被允许");
            if (req.header("sec-fetch-site") == "cross-site") throw ApiError(403, "不接受跨站请求");
        }
    }
    Json user(Db& db, const Request& req) {
        auto token = cookie_token(req);
        if (!hex_id(token, 64)) throw ApiError(401, "请先登录");
        auto rows = db.query("SELECT u.id,u.username FROM users u JOIN sessions s ON s.user_id=u.id WHERE s.token_hash=? AND s.expires_at>?", {sha256(token), now()});
        if (rows.empty()) throw ApiError(401, "登录已过期，请重新登录"); return rows[0];
    }
    Response authenticate(Db& db, const Request& req, bool registration) {
        rate_limit(); auto data = parse_body(req); auto name = field(data, "username"), password = field(data, "password");
        if (!std::regex_match(name, std::regex("[A-Za-z0-9_]{3,32}"))) throw ApiError(400, "用户名须为 3–32 位字母、数字或下划线");
        if (password.size() < 8 || password.size() > 128) throw ApiError(400, "密码须为 8–128 字节");
        int64_t uid = 0;
        std::string salt, hash;
        if (registration) {
            salt = random_hex(16); hash = password_hash(password, salt);
        } else {
            auto rows = db.query("SELECT id,salt,password_hash FROM users WHERE username=?", {name});
            salt = rows.empty() ? std::string(32, '0') : rows[0].at("salt").str();
            hash = password_hash(password, salt);
            if (rows.empty() || !equal_secret(hash, rows[0].at("password_hash").str())) throw ApiError(401, "用户名或密码错误");
            uid = rows[0].at("id").integer();
        }
        // User, session and audit must either all commit or all roll back.
        Transaction tx(db);
        if (registration) {
            if (!db.query("SELECT id FROM users WHERE username=?", {name}).empty()) throw ApiError(409, "用户名已存在");
            db.execute("INSERT INTO users(username,salt,password_hash,created_at) VALUES(?,?,?,?)", {name, salt, hash, now()});
            uid = db.inserted_id(); audit(db, uid, "register", "创建账号");
        }
        auto token = random_hex(32);
        db.execute("INSERT INTO sessions(token_hash,user_id,expires_at) VALUES(?,?,?)", {sha256(token), uid, now() + SESSION_SECONDS});
        audit(db, uid, "login", "登录");
        tx.commit();
        Response res(Json::object({{"user", Json::object({{"id", uid}, {"username", name}})}}), registration ? 201 : 200);
        res.headers["Set-Cookie"] = "fd_token=" + token + "; Path=/; HttpOnly; SameSite=Strict; Max-Age=" + std::to_string(SESSION_SECONDS);
        return res;
    }
    Response init_upload(Db& db, const Request& req, int64_t uid) {
        auto data = parse_body(req); auto name = field(data, "name"), hash = field(data, "sha256"); auto size = number(data, "size");
        valid_name(name);
        if (!hex_id(hash, 64)) throw ApiError(400, "必须提供文件的 SHA-256 校验值");
        if (size < 0 || size > MAX_FILE_BYTES) throw ApiError(413, "单个文件最大 512 MiB");
        Transaction tx(db);
        auto old = db.query("SELECT id,name,size,sha256,offset,completed,created_at,updated_at FROM uploads WHERE user_id=? AND name=? AND size=? AND sha256=? AND completed=0", {uid, name, size, hash});
        if (!old.empty()) { tx.commit(); return Response(old[0]); }
        auto stats = db.query("SELECT (SELECT COALESCE(SUM(size),0) FROM files WHERE user_id=?) + (SELECT COALESCE(SUM(size),0) FROM uploads WHERE user_id=? AND completed=0) AS used", {uid, uid});
        if (stats[0].at("used").integer() + size > QUOTA_BYTES) throw ApiError(409, "空间不足，请彻底删除回收站中的文件或取消未完成的上传");
        if (db.query("SELECT COUNT(*) AS n FROM uploads WHERE user_id=? AND completed=0", {uid})[0].at("n").integer() >= 32) throw ApiError(409, "最多保留 32 个未完成的上传");
        auto id = random_hex(16); { std::ofstream file(partial(id), std::ios::binary); if (!file) throw std::runtime_error("Cannot create upload file"); }
        try {
            db.execute("INSERT INTO uploads(id,user_id,name,size,sha256,created_at,updated_at) VALUES(?,?,?,?,?,?,?)", {id, uid, name, size, hash, now(), now()});
            tx.commit();
        } catch (...) { std::error_code ignored; fs::remove(partial(id), ignored); throw; }
        return Response(upload_by_id(db, uid, id), 201);
    }
    Response append_upload(Db& db, const Request& req, int64_t uid, const std::string& id) {
        std::lock_guard lock(file_lock(id)); auto upload = upload_by_id(db, uid, id);
        if (upload.at("completed").integer()) throw ApiError(409, "该上传已经完成");
        auto offset = upload.at("offset").integer(), size = upload.at("size").integer();
        int64_t wanted{}; auto str = req.header("upload-offset");
        auto result = std::from_chars(str.data(), str.data() + str.size(), wanted);
        if (str.empty() || result.ec != std::errc{} || result.ptr != str.data() + str.size() || wanted < 0) throw ApiError(400, "Upload-Offset 必须是非负整数");
        auto hash = req.header("x-chunk-sha256");
        if (!hex_id(hash, 64) || !equal_secret(sha256(req.body), hash)) throw ApiError(422, "分块校验失败，请重新上传该块");
        auto length = int64_t(req.body.size());
        if (!length || length > CHUNK_BYTES || wanted > size || length > size - wanted) throw ApiError(400, "分块长度无效");
        if (wanted < offset && wanted + length <= offset) {
            std::ifstream file(partial(id), std::ios::binary); file.seekg(wanted); std::string previous(size_t(length), '\0'); file.read(previous.data(), length);
            if (file.gcount() == length && equal_secret(sha256(previous), hash)) return Response(Json::object({{"offset", offset}, {"replayed", true}}));
        }
        if (wanted != offset) return Response(Json::object({{"error", "上传位置不一致，请从服务端记录的位置继续"}, {"offset", offset}}), 409);
        if (!fs::exists(partial(id))) throw ApiError(409, "临时文件丢失，请取消任务后重新上传");
        if (fs::file_size(partial(id)) < uint64_t(offset)) throw ApiError(409, "临时文件不完整，请取消任务后重新上传");
        // Discard bytes written before a previous request failed to commit its DB offset.
        fs::resize_file(partial(id), uint64_t(offset));
        HANDLE file = CreateFileW(partial(id).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot open upload for write");
        LARGE_INTEGER target{}; target.QuadPart = offset; DWORD written = 0;
        bool ok = SetFilePointerEx(file, target, nullptr, FILE_BEGIN) && WriteFile(file, req.body.data(), DWORD(length), &written, nullptr) && written == length && FlushFileBuffers(file);
        CloseHandle(file);
        if (!ok) throw std::runtime_error("Upload disk write failed");
        db.execute("UPDATE uploads SET offset=?,updated_at=? WHERE id=? AND user_id=?", {offset + length, now(), id, uid});
        return Response(Json::object({{"offset", offset + length}, {"replayed", false}}));
    }
    Response complete_upload(Db& db, int64_t uid, const std::string& id) {
        std::lock_guard lock(file_lock(id)); auto upload = upload_by_id(db, uid, id);
        if (upload.at("completed").integer()) return Response(file_by_id(db, uid, id));
        if (upload.at("offset").integer() != upload.at("size").integer()) throw ApiError(409, "文件尚未上传完整");
        // A finalization interrupted between rename and COMMIT leaves a recoverable blob.
        auto source = fs::exists(partial(id)) ? partial(id) : blob(id);
        if (!fs::is_regular_file(source) || fs::file_size(source) != uint64_t(upload.at("size").integer())) throw ApiError(409, "文件内容不完整");
        if (!equal_secret(sha256_file(source), upload.at("sha256").str())) throw ApiError(422, "整文件 SHA-256 校验失败，请取消任务并重新上传");
        Transaction tx(db);
        if (source != blob(id)) fs::rename(source, blob(id));
        db.execute("INSERT INTO files(id,user_id,name,size,sha256,created_at) VALUES(?,?,?,?,?,?)", {id, uid, upload.at("name"), upload.at("size"), upload.at("sha256"), now()});
        db.execute("UPDATE uploads SET completed=1,updated_at=? WHERE id=?", {now(), id});
        audit(db, uid, "upload", upload.at("name").str()); tx.commit();
        return Response(file_by_id(db, uid, id), 201);
    }
    Response shared(Db& db, const Request& req, const std::vector<std::string>& p) {
        if (p.size() < 3 || !hex_id(p[2], 64) || (req.method != "GET" && req.method != "HEAD")) throw ApiError(404, "分享链接不存在");
        auto rows = db.query("SELECT f.id,f.name,f.size,f.sha256,f.created_at,s.expires_at FROM shares s JOIN files f ON f.id=s.file_id WHERE s.token_hash=? AND s.expires_at>? AND f.deleted_at IS NULL", {sha256(p[2]), now()});
        if (rows.empty()) throw ApiError(404, "分享链接已失效或被撤销");
        auto& f = rows[0];
        if (p.size() == 3) return Response(f);
        if (p.size() == 4 && p[3] == "download") {
            std::lock_guard lock(file_lock(f.at("id").str()));
            // A file can enter trash while this request waits for its lock.
            rows = db.query("SELECT f.id,f.name,f.size,f.sha256 FROM shares s JOIN files f ON f.id=s.file_id WHERE s.token_hash=? AND s.expires_at>? AND f.deleted_at IS NULL", {sha256(p[2]), now()});
            if (rows.empty()) throw ApiError(404, "分享链接已失效或被撤销");
            return file_response(req, blob(rows[0].at("id").str()), rows[0].at("name").str(), rows[0].at("sha256").str());
        }
        throw ApiError(404, "接口不存在");
    }
    Response restore_file(Db& db, int64_t uid, const std::string& id) {
        std::lock_guard lock(file_lock(id)); auto f = file_record(db, uid, id);
        if (!f.at("deleted_at").is_int()) return Response(file_by_id(db, uid, id));
        if (!fs::is_regular_file(blob(id)) || fs::file_size(blob(id)) != uint64_t(f.at("size").integer()))
            throw ApiError(409, "文件内容缺失或不完整，无法恢复；请从备份找回");
        if (!equal_secret(sha256_file(blob(id)), f.at("sha256").str()))
            throw ApiError(422, "文件校验失败，暂不能恢复；请从备份找回");
        Transaction tx(db);
        db.execute("UPDATE files SET deleted_at=NULL WHERE id=? AND user_id=?", {id, uid});
        audit(db, uid, "restore", f.at("name").str()); tx.commit();
        return Response(file_by_id(db, uid, id));
    }
    Response purge_file(Db& db, int64_t uid, const std::string& id) {
        std::lock_guard lock(file_lock(id)); auto f = file_record(db, uid, id);
        if (!f.at("deleted_at").is_int()) throw ApiError(409, "该资料已恢复，请先移入回收站");
        std::shared_ptr<void> deletion;
        auto attributes = GetFileAttributesW(blob(id).c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES) {
            if (attributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY))
                throw ApiError(409, "文件被占用或暂时无法删除，请稍后重试");
            HANDLE handle = CreateFileW(blob(id).c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle == INVALID_HANDLE_VALUE) throw ApiError(409, "文件被占用或暂时无法删除，请稍后重试");
            deletion = std::shared_ptr<void>(handle, [](void* h) { CloseHandle(static_cast<HANDLE>(h)); });
        } else {
            auto error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
                throw ApiError(409, "文件暂时无法访问，请稍后重试");
        }
        // Acquire delete access first; a DB failure must leave the blob recoverable.
        Transaction tx(db);
        db.execute("DELETE FROM files WHERE id=? AND user_id=?", {id, uid});
        db.execute("DELETE FROM uploads WHERE id=? AND user_id=?", {id, uid});
        audit(db, uid, "purge", f.at("name").str()); tx.commit();
        bool pending = false;
        if (deletion) {
            FILE_DISPOSITION_INFO disposition{TRUE};
            pending = !SetFileInformationByHandle(static_cast<HANDLE>(deletion.get()), FileDispositionInfo, &disposition, sizeof(disposition));
        }
        // On an exceptional post-commit OS failure, startup orphan cleanup retries.
        return Response(Json::object({{"ok", true}, {"cleanup_pending", pending}}));
    }
public:
    explicit Impl(Config c) : config(std::move(c)) {
        fs::create_directories(config.data / "blobs"); fs::create_directories(config.data / "uploads");
        Db db(database()); db.initialize();
        // Recover orphan bytes from failed create/cancel/delete operations, never traverse outside data.
        for (auto& entry : fs::directory_iterator(config.data / "uploads")) {
            auto stem = entry.path().stem().string();
            if (entry.is_regular_file() && entry.path().extension() == ".part" && hex_id(stem) && db.query("SELECT id FROM uploads WHERE id=? AND completed=0", {stem}).empty()) { std::error_code ec; fs::remove(entry.path(), ec); }
        }
        for (auto& entry : fs::directory_iterator(config.data / "blobs")) {
            auto id = entry.path().filename().string();
            if (entry.is_regular_file() && hex_id(id) && db.query("SELECT id FROM files WHERE id=? UNION SELECT id FROM uploads WHERE id=? AND completed=0", {id, id}).empty()) { std::error_code ec; fs::remove(entry.path(), ec); }
        }
    }
    Response handle(const Request& req) {
        ++request_count; guard(req);
        bool get = req.method == "GET" || req.method == "HEAD";
        const std::map<std::string, std::string> assets{
            {"/app.js", "app.js"}, {"/style.css", "style.css"}, {"/hash.js", "hash.js"},
            {"/client.js", "client.js"}, {"/uploader.js", "uploader.js"}, {"/hash-worker.js", "hash-worker.js"}
        };
        if (get && (req.path == "/" || req.path.substr(0, 3) == "/s/" || assets.count(req.path))) {
            std::string name = assets.count(req.path) ? assets.at(req.path) : "index.html";
            std::ifstream file(config.web / name, std::ios::binary);
            if (!file) throw ApiError(404, "界面文件缺失，请重新构建项目");
            Response res; res.body = std::string(std::istreambuf_iterator<char>(file), {});
            res.headers["Content-Type"] = name == "style.css" ? "text/css; charset=utf-8" : name == "index.html" ? "text/html; charset=utf-8" : "text/javascript; charset=utf-8";
            return res;
        }
        if (get && req.path == "/api/health") {
            Db connection(database());
            bool setup = connection.query("SELECT id FROM users LIMIT 1").empty();
            return Response(Json::object({{"status", "ok"}, {"service", "filedock"}, {"version", "0.3.0"}, {"trash_supported", true},
                {"setup_required", setup}, {"share_scope", "local"}, {"requests", request_count.load()},
                {"chunk_bytes", CHUNK_BYTES}, {"max_file_bytes", MAX_FILE_BYTES}, {"quota_bytes", QUOTA_BYTES}}));
        }
        Db db(database());
        if (req.method == "POST" && req.path == "/api/register") return authenticate(db, req, true);
        if (req.method == "POST" && req.path == "/api/login") return authenticate(db, req, false);
        auto p = parts(req.path);
        if (p.size() >= 2 && p[0] == "api" && p[1] == "shared") return shared(db, req, p);
        auto current = user(db, req); auto uid = current.at("id").integer();
        // Cookies are shared across tabs; reject requests from an older account UI.
        auto expected_user = req.header("x-filedock-user");
        if (!expected_user.empty() && expected_user != std::to_string(uid))
            throw ApiError(401, "账号已在其他页面切换，请重新登录；未完成任务仍保留在原账号中");

        if (get && req.path == "/api/me") return Response(Json::object({{"user", current}}));
        if (req.method == "POST" && req.path == "/api/logout") {
            db.execute("DELETE FROM sessions WHERE token_hash=?", {sha256(cookie_token(req))});
            Response res(Json::object({{"ok", true}})); res.headers["Set-Cookie"] = "fd_token=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0"; return res;
        }
        if (get && req.path == "/api/stats") {
            // One statement gives a consistent snapshot while uploads are finalized.
            auto s = db.query(
                "SELECT f.files,f.used_bytes,f.trash_files,f.trash_bytes,p.uploads,p.reserved_bytes,s.shares FROM "
                "(SELECT COUNT(CASE WHEN deleted_at IS NULL THEN 1 END) AS files,COALESCE(SUM(size),0) AS used_bytes,"
                "COUNT(deleted_at) AS trash_files,COALESCE(SUM(CASE WHEN deleted_at IS NOT NULL THEN size ELSE 0 END),0) AS trash_bytes FROM files WHERE user_id=?) f CROSS JOIN "
                "(SELECT COUNT(*) AS uploads,COALESCE(SUM(size),0) AS reserved_bytes FROM uploads WHERE user_id=? AND completed=0) p CROSS JOIN "
                "(SELECT COUNT(*) AS shares FROM shares WHERE user_id=? AND expires_at>?) s", {uid, uid, uid, now()})[0];
            return Response(Json::object({{"files", s.at("files")}, {"used_bytes", s.at("used_bytes")},
                {"trash_files", s.at("trash_files")}, {"trash_bytes", s.at("trash_bytes")},
                {"reserved_bytes", s.at("reserved_bytes")}, {"uploads", s.at("uploads")}, {"shares", s.at("shares")}, {"quota_bytes", QUOTA_BYTES}}));
        }
        if (get && req.path == "/api/files") {
            auto search = query_value(req.query, "q");
            return Response(Json::object({{"files", db.query("SELECT id,name,size,sha256,created_at FROM files WHERE user_id=? AND deleted_at IS NULL AND instr(lower(name),lower(?))>0 ORDER BY created_at DESC,id DESC", {uid, search})}}));
        }
        if (get && req.path == "/api/trash")
            return Response(Json::object({{"files", db.query("SELECT id,name,size,sha256,created_at,deleted_at FROM files WHERE user_id=? AND deleted_at IS NOT NULL ORDER BY deleted_at DESC,id DESC", {uid})}}));
        if (get && req.path == "/api/uploads") return Response(Json::object({{"uploads", db.query("SELECT id,name,size,sha256,offset,completed,created_at,updated_at FROM uploads WHERE user_id=? AND completed=0 ORDER BY created_at DESC", {uid})}}));
        if (req.method == "POST" && req.path == "/api/uploads") return init_upload(db, req, uid);
        if (get && req.path == "/api/audit") return Response(Json::object({{"events", db.query("SELECT id,action,detail,created_at FROM audit WHERE user_id=? ORDER BY id DESC LIMIT 50", {uid})}}));
        if (get && req.path == "/api/shares") return Response(Json::object({{"shares", db.query("SELECT s.id,s.file_id,f.name,s.expires_at,s.created_at FROM shares s JOIN files f ON f.id=s.file_id WHERE s.user_id=? AND s.expires_at>? ORDER BY s.created_at DESC", {uid, now()})}}));
        if (p.size() >= 3 && p[0] == "api" && hex_id(p[2])) {
            const auto& id = p[2];
            if (p[1] == "trash") {
                if (p.size() == 4 && p[3] == "restore" && req.method == "POST") return restore_file(db, uid, id);
                if (p.size() == 3 && req.method == "DELETE") return purge_file(db, uid, id);
                throw ApiError(404, "接口不存在");
            }
            if (p[1] == "uploads") {
                if (p.size() == 3 && get) return Response(upload_by_id(db, uid, id));
                if (p.size() == 3 && req.method == "PUT") return append_upload(db, req, uid, id);
                if (p.size() == 4 && p[3] == "complete" && req.method == "POST") return complete_upload(db, uid, id);
                if (p.size() == 3 && req.method == "DELETE") {
                    std::lock_guard lock(file_lock(id)); auto u = upload_by_id(db, uid, id);
                    if (u.at("completed").integer()) throw ApiError(409, "上传已完成，请在资料列表删除文件");
                    Transaction tx(db); db.execute("DELETE FROM uploads WHERE id=? AND user_id=?", {id, uid}); tx.commit();
                    std::error_code ec; fs::remove(partial(id), ec); fs::remove(blob(id), ec); return Response(Json::object({{"ok", true}}));
                }
            }
            if (p[1] == "files") {
                std::lock_guard lock(file_lock(id));
                auto f = (p.size() == 3 && req.method == "DELETE") ? file_record(db, uid, id) : file_by_id(db, uid, id);
                if (p.size() == 4 && p[3] == "download" && get) return file_response(req, blob(id), f.at("name").str(), f.at("sha256").str());
                if (p.size() == 3 && req.method == "PATCH") {
                    auto name = field(parse_body(req), "name"); valid_name(name); Transaction tx(db);
                    db.execute("UPDATE files SET name=? WHERE id=? AND user_id=?", {name, id, uid}); audit(db, uid, "rename", name); tx.commit(); return Response(file_by_id(db, uid, id));
                }
                if (p.size() == 3 && req.method == "DELETE") {
                    if (f.at("deleted_at").is_int()) return Response(Json::object({{"ok", true}}));
                    Transaction tx(db);
                    db.execute("UPDATE files SET deleted_at=? WHERE id=? AND user_id=?", {now(), id, uid});
                    db.execute("DELETE FROM shares WHERE file_id=? AND user_id=?", {id, uid});
                    audit(db, uid, "trash", f.at("name").str()); tx.commit();
                    return Response(Json::object({{"ok", true}}));
                }
                if (p.size() == 4 && p[3] == "shares" && req.method == "POST") {
                    auto hours = number(parse_body(req), "hours");
                    if (hours < 1 || hours > 168) throw ApiError(400, "分享有效期须为 1–168 小时");
                    auto token = random_hex(32), share_id = random_hex(16);
                    Transaction tx(db); db.execute("INSERT INTO shares(id,token_hash,file_id,user_id,expires_at,created_at) VALUES(?,?,?,?,?,?)", {share_id, sha256(token), id, uid, now() + hours * 3600, now()});
                    audit(db, uid, "share", f.at("name").str()); tx.commit();
                    return Response(Json::object({{"id", share_id}, {"url", "/s/" + token}, {"expires_at", now() + hours * 3600}}), 201);
                }
            }
            if (p[1] == "shares" && p.size() == 4 && p[3] == "rotate" && req.method == "POST") {
                Transaction tx(db);
                auto rows = db.query("SELECT s.expires_at,f.name FROM shares s JOIN files f ON f.id=s.file_id WHERE s.id=? AND s.user_id=? AND s.expires_at>?", {id, uid, now()});
                if (rows.empty()) throw ApiError(404, "分享不存在、已过期或无权操作");
                auto token = random_hex(32);
                db.execute("UPDATE shares SET token_hash=? WHERE id=? AND user_id=?", {sha256(token), id, uid});
                audit(db, uid, "share_rotate", rows[0].at("name").str());
                tx.commit();
                return Response(Json::object({{"id", id}, {"url", "/s/" + token}, {"expires_at", rows[0].at("expires_at")}}));
            }
            if (p[1] == "shares" && p.size() == 3 && req.method == "DELETE") {
                if (db.execute("DELETE FROM shares WHERE id=? AND user_id=?", {id, uid}) == 0) throw ApiError(404, "分享不存在或无权操作");
                return Response(Json::object({{"ok", true}}));
            }
        }
        throw ApiError(404, "接口不存在");
    }
};
App::App(Config config) : impl(std::make_unique<Impl>(std::move(config))) {}
App::~App() = default;
Response App::handle(const Request& request) { return impl->handle(request); }
}
