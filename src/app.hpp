#pragma once
#include "storage.hpp"
#include <memory>
namespace fd {
inline constexpr int64_t CHUNK_BYTES = 1024 * 1024;
inline constexpr int64_t MAX_FILE_BYTES = 512LL * 1024 * 1024;
inline constexpr int64_t QUOTA_BYTES = 2LL * 1024 * 1024 * 1024;
inline constexpr int64_t SESSION_SECONDS = 7 * 86400;
struct Config { fs::path data, web; int port = 8787; };
class App {
    class Impl;
    std::unique_ptr<Impl> impl;
public:
    explicit App(Config config);
    ~App();
    App(const App&) = delete;
    App& operator=(const App&) = delete;
    Response handle(const Request& request);
};
}
