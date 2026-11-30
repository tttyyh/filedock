#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "json.hpp"
#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>

namespace fd {
namespace fs = std::filesystem;
struct ApiError : std::runtime_error {
    int status;
    ApiError(int code, std::string message) : std::runtime_error(std::move(message)), status(code) {}
};
struct Request {
    std::string method, path, query, body;
    std::map<std::string, std::string> headers;
    std::string header(const std::string& key) const { auto i = headers.find(key); return i == headers.end() ? "" : i->second; }
};
struct Response {
    int status = 200;
    std::string body;
    std::map<std::string, std::string> headers;
    fs::path file;
    std::shared_ptr<void> file_handle;
    uint64_t file_offset = 0, file_length = 0;
    Response() = default;
    explicit Response(Json value, int code = 200) : status(code), body(value.dump()) { headers["Content-Type"] = "application/json; charset=utf-8"; }
};
std::string url_encode(std::string_view input);
std::string url_decode(std::string_view input);
std::string query_value(const std::string& query, const std::string& name);
Response file_response(const Request& req, const fs::path& path, const std::string& name, const std::string& hash);
class HttpServer {
    SOCKET listener = INVALID_SOCKET;
    std::atomic<bool> running{true};
    uint32_t request_timeout_ms;

public:
    explicit HttpServer(uint32_t timeout_ms = 15000) : request_timeout_ms(timeout_ms) {}
    ~HttpServer();
    bool listen(int port, const std::function<Response(const Request&)>& handler, const std::function<void()>& on_ready = {});
    void stop();
};
}
