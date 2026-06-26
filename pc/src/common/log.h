// Minimal thread-safe logging. No dependencies.
#pragma once
#include <cstdio>
#include <mutex>
#include <string>

namespace cumalica {

enum class LogLevel { Debug, Info, Warn, Error };

class Log {
public:
    static LogLevel& level() { static LogLevel l = LogLevel::Info; return l; }

    template <class... Args>
    static void write(LogLevel lvl, const char* tag, const char* fmt, Args... args) {
        if (lvl < level()) return;
        static std::mutex mtx;
        std::lock_guard<std::mutex> lk(mtx);
        std::fprintf(stderr, "[%s][%s] ", name(lvl), tag);
        std::fprintf(stderr, fmt, args...);
        std::fprintf(stderr, "\n");
    }

private:
    static const char* name(LogLevel l) {
        switch (l) {
            case LogLevel::Debug: return "DBG";
            case LogLevel::Info:  return "INF";
            case LogLevel::Warn:  return "WRN";
            default:              return "ERR";
        }
    }
};

} // namespace cumalica

#define LOGD(tag, ...) ::cumalica::Log::write(::cumalica::LogLevel::Debug, tag, __VA_ARGS__)
#define LOGI(tag, ...) ::cumalica::Log::write(::cumalica::LogLevel::Info,  tag, __VA_ARGS__)
#define LOGW(tag, ...) ::cumalica::Log::write(::cumalica::LogLevel::Warn,  tag, __VA_ARGS__)
#define LOGE(tag, ...) ::cumalica::Log::write(::cumalica::LogLevel::Error, tag, __VA_ARGS__)
