#include "http.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <set>
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

namespace fd {
namespace {
constexpr size_t MAX_HEADERS = 16384, MAX_BODY = 1024 * 1024;
std::string lower(std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A'; return s; }
std::string trim(std::string s) {
    auto a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
uint64_t decimal(std::string_view s) {
    uint64_t n{}; auto r = std::from_chars(s.data(), s.data() + s.size(), n);
    if (s.empty() || r.ec != std::errc{} || r.ptr != s.data() + s.size()) throw ApiError(400, "Invalid Content-Length or range");
    return n;
}
using Clock = std::chrono::steady_clock;
bool token_char(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || std::string("!#$%&'*+-.^_`|~").find(c) != std::string::npos;
}
int receive(SOCKET socket, char* buffer, int size, Clock::time_point deadline, const std::atomic<bool>& running) {
    while (running) {
        auto left = std::chrono::duration_cast<std::chrono::microseconds>(deadline - Clock::now()).count();
        if (left <= 0) throw ApiError(408, "Request deadline exceeded");
        fd_set reads; FD_ZERO(&reads); FD_SET(socket, &reads);
        timeval wait{0, long(std::min<int64_t>(left, 100000))};
        int ready = select(0, &reads, nullptr, nullptr, &wait);
        if (!running) break;
        if (ready == 0) continue;
        if (ready == SOCKET_ERROR) throw ApiError(400, "Request connection failed");
        int got = recv(socket, buffer, size, 0);
        if (got == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) continue;
        if (Clock::now() >= deadline) throw ApiError(408, "Request deadline exceeded");
        return got;
    }
    throw ApiError(503, "Service stopping");
}
Request read_request(SOCKET socket, Clock::time_point deadline, const std::atomic<bool>& running) {
    std::string input; char buffer[8192]; size_t end;
    while ((end = input.find("\r\n\r\n")) == std::string::npos) {
        if (input.size() > MAX_HEADERS) throw ApiError(431, "Request headers too large");
        int got = receive(socket, buffer, sizeof(buffer), deadline, running);
        if (got <= 0) throw ApiError(400, "Incomplete request headers");
        input.append(buffer, got);
    }
    if (end > MAX_HEADERS) throw ApiError(431, "Request headers too large");
    auto line_end = input.find("\r\n");
    if (line_end == std::string::npos) throw ApiError(400, "Invalid request line");
    auto first = input.substr(0, line_end); auto sp = first.find(' '), sp2 = first.find(' ', sp + 1);
    if (sp == std::string::npos || sp2 == std::string::npos || first.find(' ', sp2 + 1) != std::string::npos) throw ApiError(400, "Invalid request line");
    auto version = first.substr(sp2 + 1);
    if (version != "HTTP/1.1" && version != "HTTP/1.0") throw ApiError(505, "HTTP version unsupported");
    Request req; req.method = first.substr(0, sp); auto target = first.substr(sp + 1, sp2 - sp - 1);
    if (req.method.empty() || !std::all_of(req.method.begin(), req.method.end(), token_char))
        throw ApiError(400, "Invalid HTTP method");
    for (unsigned char c : target) if (c <= 32 || c == 127) throw ApiError(400, "Invalid request target");

    if (target.empty() || target[0] != '/' || target.find('#') != std::string::npos || target.size() > 4096) throw ApiError(400, "Invalid request target");
    auto question = target.find('?'); req.path = target.substr(0, question); if (question != std::string::npos) req.query = target.substr(question + 1);
    size_t cursor = line_end + 2;
    while (cursor < end) {
        auto next = input.find("\r\n", cursor); auto line = input.substr(cursor, next - cursor); auto colon = line.find(':');
        if (colon == std::string::npos || colon == 0) throw ApiError(400, "Invalid header");
        auto key = lower(line.substr(0, colon)), val = trim(line.substr(colon + 1));
        for (unsigned char c : key) if (!token_char(c)) throw ApiError(400, "Invalid header name");
        for (unsigned char c : val) if ((c < 32 && c != '\t') || c == 127) throw ApiError(400, "Invalid header value");
        if (!req.headers.emplace(key, val).second) throw ApiError(400, "Duplicate header");
        cursor = next + 2;
    }
    if (req.header("host").empty()) throw ApiError(400, "Host required");
    if (req.headers.count("transfer-encoding")) throw ApiError(501, "Chunked HTTP request bodies are unsupported; use Content-Length");
    if (!req.header("expect").empty()) throw ApiError(417, "Expect is unsupported");
    auto length = req.headers.count("content-length") ? decimal(req.header("content-length")) : 0;
    if (length > MAX_BODY) throw ApiError(413, "Body exceeds 1 MiB; use the resumable upload API");
    req.body = input.substr(end + 4);
    if (req.body.size() > length) throw ApiError(400, "Body exceeds Content-Length");
    while (req.body.size() < length) {
        int got = receive(socket, buffer, int(std::min<uint64_t>(sizeof(buffer), length - req.body.size())), deadline, running);
        if (got <= 0) throw ApiError(400, "Incomplete request body");
        req.body.append(buffer, got);
    }
    return req;
}
bool send_all(SOCKET socket, const char* data, size_t size, const std::atomic<bool>& running, Clock::time_point deadline) {
    while (size && running) {
        auto left = std::chrono::duration_cast<std::chrono::microseconds>(deadline - Clock::now()).count();
        if (left <= 0) return false;
        fd_set writes; FD_ZERO(&writes); FD_SET(socket, &writes);
        timeval wait{0, long(std::min<int64_t>(left, 100000))};
        int ready = select(0, nullptr, &writes, nullptr, &wait);
        if (!running || ready == SOCKET_ERROR) return false;
        if (ready == 0) continue;
        int sent = send(socket, data, int(std::min<size_t>(size, 65536)), 0);
        if (sent == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) continue;
        if (sent <= 0) return false;
        data += sent; size -= sent;
    }
    return size == 0;
}
std::string reason(int status) {
    switch (status) {
    case 200:return "OK"; case 201:return "Created"; case 206:return "Partial Content"; case 204:return "No Content";
    case 400:return "Bad Request"; case 401:return "Unauthorized"; case 403:return "Forbidden"; case 404:return "Not Found";
    case 408:return "Request Timeout"; case 505:return "HTTP Version Not Supported";
    case 409:return "Conflict"; case 413:return "Content Too Large"; case 416:return "Range Not Satisfiable";
    case 417:return "Expectation Failed"; case 422:return "Unprocessable Content"; case 429:return "Too Many Requests";
    case 431:return "Request Header Fields Too Large"; case 501:return "Not Implemented"; case 503:return "Service Unavailable";
    default:return "Internal Server Error";
    }
}
void send_response(SOCKET socket, Response res, bool head, const std::atomic<bool>& running) {
    const auto deadline = Clock::now() + std::chrono::minutes(2);
    res.headers["Connection"] = "close";
    res.headers["X-Content-Type-Options"] = "nosniff";
    res.headers["Referrer-Policy"] = "no-referrer";
    res.headers["X-Frame-Options"] = "DENY";
    res.headers["Cache-Control"] = "no-store";
    res.headers["Content-Security-Policy"] = "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'self'";
    res.headers["Content-Length"] = std::to_string(res.file.empty() ? res.body.size() : res.file_length);
    std::string out = "HTTP/1.1 " + std::to_string(res.status) + " " + reason(res.status) + "\r\n";
    for (auto& [k, v] : res.headers) out += k + ": " + v + "\r\n";
    out += "\r\n";
    if (!send_all(socket, out.data(), out.size(), running, deadline) || head) return;
    if (res.file.empty()) { send_all(socket, res.body.data(), res.body.size(), running, deadline); return; }
    HANDLE file = static_cast<HANDLE>(res.file_handle.get());
    if (!file || file == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER offset{}; offset.QuadPart = res.file_offset;
    if (!SetFilePointerEx(file, offset, nullptr, FILE_BEGIN)) return;
    char buffer[65536]; auto left = res.file_length;
    while (left) {
        DWORD got = 0;
        if (!ReadFile(file, buffer, DWORD(std::min<uint64_t>(sizeof(buffer), left)), &got, nullptr) || !got || !send_all(socket, buffer, got, running, deadline)) break;
        left -= got;
    }
}
}
std::string url_encode(std::string_view input) {
    constexpr char hex[] = "0123456789ABCDEF"; std::string out;
    for (unsigned char c : input) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}
std::string url_decode(std::string_view input) {
    std::string out;
    auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    for (size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '%') {
            if (i + 2 >= input.size() || hex(input[i + 1]) < 0 || hex(input[i + 2]) < 0) throw ApiError(400, "Invalid URL encoding");
            out += char(hex(input[i + 1]) * 16 + hex(input[i + 2])); i += 2;
        } else out += input[i] == '+' ? ' ' : input[i];
    }
    return out;
}
std::string query_value(const std::string& query, const std::string& name) {
    size_t start = 0;
    while (start < query.size()) {
        auto end = query.find('&', start); auto entry = query.substr(start, end == std::string::npos ? std::string::npos : end - start); auto eq = entry.find('=');
        if (url_decode(entry.substr(0, eq)) == name) return eq == std::string::npos ? "" : url_decode(entry.substr(eq + 1));
        if (end == std::string::npos) break; start = end + 1;
    }
    return "";
}
Response file_response(const Request& req, const fs::path& path, const std::string& name, const std::string& hash) {
    if (!fs::is_regular_file(path)) throw ApiError(404, "文件不存在");
    auto size = fs::file_size(path); Response res;
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) throw ApiError(404, "文件无法读取");
    res.file_handle = std::shared_ptr<void>(handle, [](void* h) { CloseHandle(static_cast<HANDLE>(h)); });
    res.file = path; res.file_length = size;
    res.headers["Content-Type"] = "application/octet-stream";
    res.headers["Content-Disposition"] = "attachment; filename=\"download\"; filename*=UTF-8''" + url_encode(name);
    res.headers["Accept-Ranges"] = "bytes";
    res.headers["X-Content-SHA256"] = hash;
    auto range = req.header("range");
    if (!range.empty()) {
        bool valid = false;
        try {
            if (range.substr(0, 6) != "bytes=" || range.find(',') != std::string::npos || !size) throw ApiError(416, "Invalid range");
            auto s = range.substr(6); auto dash = s.find('-'); if (dash == std::string::npos) throw ApiError(416, "Invalid range");
            uint64_t from, to;
            if (dash == 0) { auto tail = decimal(s.substr(1)); if (!tail) throw ApiError(416, "Invalid range"); from = size - std::min(tail, size); to = size - 1; }
            else { from = decimal(s.substr(0, dash)); to = dash + 1 == s.size() ? size - 1 : std::min(decimal(s.substr(dash + 1)), size - 1); }
            if (from >= size || to < from) throw ApiError(416, "Invalid range");
            res.status = 206; res.file_offset = from; res.file_length = to - from + 1;
            res.headers["Content-Range"] = "bytes " + std::to_string(from) + "-" + std::to_string(to) + "/" + std::to_string(size); valid = true;
        } catch (const ApiError&) {}
        if (!valid) { res = Response(Json::object({{"error", "下载范围无效"}}), 416); res.headers["Content-Range"] = "bytes */" + std::to_string(size); }
    }
    return res;
}
HttpServer::~HttpServer() { stop(); }
void HttpServer::stop() { running = false; }
bool HttpServer::listen(int port, const std::function<Response(const Request&)>& handler, const std::function<void()>& on_ready) {
    WSADATA data{}; if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return false;
    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); if (listener == INVALID_SOCKET) { WSACleanup(); return false; }
    BOOL exclusive = TRUE; setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
    sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_port = htons(u_short(port)); addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR || ::listen(listener, 64) == SOCKET_ERROR) {
        closesocket(listener); listener = INVALID_SOCKET; WSACleanup(); return false;
    }
    struct Pending { SOCKET socket; Clock::time_point deadline; };
    std::mutex mutex; std::condition_variable cv; std::queue<Pending> queue;
    std::set<SOCKET> clients; bool done = false;
    std::vector<std::thread> workers;
    auto close_client = [&](SOCKET client) {
        std::lock_guard lock(mutex);
        clients.erase(client); shutdown(client, SD_SEND); closesocket(client);
    };
    try {
        for (int i = 0; i < 8; ++i) workers.emplace_back([&] {
            while (true) {
                Pending pending;
                { std::unique_lock lock(mutex); cv.wait(lock, [&] { return done || !queue.empty(); });
                  if (done) return; pending = queue.front(); queue.pop(); }
                auto client = pending.socket;
                bool head = false;
                try {
                    auto req = read_request(client, pending.deadline, running); head = req.method == "HEAD";
                    if (!running) throw ApiError(503, "Service stopping");
                    send_response(client, handler(req), head, running);
                } catch (const ApiError& e) {
                    try { send_response(client, Response(Json::object({{"error", e.what()}}), e.status), head, running); } catch (...) {}
                } catch (const std::exception& e) {
                    std::cerr << "Request failed: " << e.what() << '\n';
                    try { send_response(client, Response(Json::object({{"error", "服务暂时不可用，请稍后重试"}}), 500), head, running); } catch (...) {}
                } catch (...) {}
                close_client(client);
            }
        });
    } catch (...) {
        { std::lock_guard lock(mutex); done = true; } cv.notify_all();
        for (auto& worker : workers) worker.join();
        closesocket(listener); listener = INVALID_SOCKET; WSACleanup(); return false;
    }
    if (on_ready) on_ready();
    while (running) {
        fd_set readfds; FD_ZERO(&readfds); FD_SET(listener, &readfds); timeval wait{0, 200000};
        if (select(0, &readfds, nullptr, nullptr, &wait) <= 0) continue;
        auto client = accept(listener, nullptr, nullptr); if (client == INVALID_SOCKET) continue;
        // Nonblocking I/O plus short select waits makes cancellation independent
        // of how a Windows provider handles shutdown during a pending recv.
        u_long nonblocking = 1;
        if (ioctlsocket(client, FIONBIO, &nonblocking) == SOCKET_ERROR) { closesocket(client); continue; }

        bool full;
        { std::lock_guard lock(mutex); full = queue.size() >= 64; if (!full) { clients.insert(client); queue.push({client, Clock::now() + std::chrono::milliseconds(request_timeout_ms)}); } }
        if (full) { closesocket(client); } else cv.notify_one();
    }
    closesocket(listener); listener = INVALID_SOCKET;
    {
        std::lock_guard lock(mutex); done = true;
        // Break active recv/send calls immediately; queued clients never enter handlers.
        for (auto client : clients) shutdown(client, SD_BOTH);
        while (!queue.empty()) {
            auto client = queue.front().socket; queue.pop(); clients.erase(client); closesocket(client);
        }
    }
    cv.notify_all();
    for (auto& worker : workers) worker.join(); WSACleanup(); return true;
}
}
