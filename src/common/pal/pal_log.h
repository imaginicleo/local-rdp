#pragma once
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include "pal_time.h"

namespace lrdp::pal {

enum class LogLevel : uint8_t {
    Debug = 0,
    Info  = 1,
    Warn  = 2,
    Error = 3,
};

using LogCallback = std::function<void(LogLevel, std::string_view)>;

class Logger {
public:
    static Logger& instance() {
        static Logger inst;
        return inst;
    }

    void setCallback(LogCallback cb) {
        std::lock_guard<std::mutex> lk(mu_);
        cb_ = std::move(cb);
    }

    void log(LogLevel lvl, std::string_view msg) {
        std::lock_guard<std::mutex> lk(mu_);
        if (cb_) {
            cb_(lvl, msg);
            return;
        }
        double sec = static_cast<double>(monotonicTimeUs()) / 1e6;
        const char* tag = (lvl == LogLevel::Error) ? "ERR" : (lvl == LogLevel::Warn ? "WRN" : "INF");
        fprintf(lvl == LogLevel::Error ? stderr : stdout, "[%.3f][%s] %.*s\n",
                sec, tag, static_cast<int>(msg.size()), msg.data());
        fflush(lvl == LogLevel::Error ? stderr : stdout);
    }

private:
    std::mutex mu_;
    LogCallback cb_;
};

inline void logInfo(std::string_view msg)  { Logger::instance().log(LogLevel::Info, msg); }
inline void logWarn(std::string_view msg)  { Logger::instance().log(LogLevel::Warn, msg); }
inline void logError(std::string_view msg) { Logger::instance().log(LogLevel::Error, msg); }

} // namespace lrdp::pal
