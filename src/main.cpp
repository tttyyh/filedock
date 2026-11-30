#include "app.hpp"
#include <iostream>
#include <shellapi.h>
namespace fd {
HttpServer* active_server = nullptr;
BOOL WINAPI stop_console(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT || event == CTRL_CLOSE_EVENT) { if (active_server) active_server->stop(); return TRUE; }
    return FALSE;
}
}

int wmain(int argc, wchar_t** argv) {
    using namespace fd;
    try {
        wchar_t exe_path[32768]; auto length = GetModuleFileNameW(nullptr, exe_path, 32768);
        if (!length || length == 32768) throw std::runtime_error("Executable path unavailable");
        auto home = fs::path(exe_path).parent_path(); Config config{home / "data", home / "web", 8787};
        bool open_browser = false;
        for (int i = 1; i < argc; ++i) {
            std::wstring arg = argv[i];
            if (arg == L"--help") { std::cout << "FileDock 0.2.0\n  --port 8787 --data PATH --web PATH [--open-browser]\nLocal-only service on 127.0.0.1\n"; return 0; }
            if (arg == L"--open-browser") { open_browser = true; continue; }
            if (i + 1 >= argc) throw std::runtime_error("Missing option value");
            if (arg == L"--port") { std::wstring value = argv[++i]; size_t used; config.port = std::stoi(value, &used); if (used != value.size()) throw std::runtime_error("Invalid port"); }
            else if (arg == L"--data") config.data = fs::absolute(argv[++i]);
            else if (arg == L"--web") config.web = fs::absolute(argv[++i]);
            else throw std::runtime_error("Unknown option");
        }
        if (config.port < 1024 || config.port > 65535) throw std::runtime_error("Port must be 1024..65535");
        if (!fs::is_regular_file(config.web / "index.html")) throw std::runtime_error("web/index.html missing; build the project first");
        fs::create_directories(config.data);
        // One process owns a data directory, including its upload offsets and cleanup.
        auto lock_path = config.data / ".instance.lock";
        HANDLE instance = CreateFileW(lock_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (instance == INVALID_HANDLE_VALUE) throw std::runtime_error("Data directory is already in use or not writable");
        struct Close { HANDLE h; ~Close(){ CloseHandle(h); } } owner{instance};
        App app(config); HttpServer server; active_server = &server; SetConsoleCtrlHandler(stop_console, TRUE);
        auto ready = [&] {
            std::cout << "FileDock 0.2.0 | http://127.0.0.1:" << config.port << "\nPress Ctrl+C to stop.\n" << std::flush;
            if (open_browser) {
                auto url = L"http://127.0.0.1:" + std::to_wstring(config.port);
                auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
                if (result <= 32) std::cerr << "Open the local URL above in your browser.\n";
            }
        };
        if (!server.listen(config.port, [&](const Request& req) { return app.handle(req); }, ready)) throw std::runtime_error("Cannot listen on local port (it may be occupied)");
        active_server = nullptr; SetConsoleCtrlHandler(stop_console, FALSE); return 0;
    } catch (const std::exception& e) { std::cerr << "FileDock: " << e.what() << '\n'; return 1; }
}
