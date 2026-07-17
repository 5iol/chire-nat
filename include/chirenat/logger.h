#ifndef LOGGER_H
#define LOGGER_H

#ifdef _WIN32
#undef ERROR
#endif

#include <iostream>
#include <fstream>
#include <string>
#include <mutex>
#include <chrono>
#include <ctime>
#include <sstream>
#include <cstdio>
#include <atomic>

extern std::atomic<bool> g_log_enabled;
extern std::atomic<int> g_log_level;

#ifdef _WIN32
#include <direct.h>
#include <errno.h>
#define mkdir_win(path) _mkdir(path)
#else
#include <sys/select.h>
#include <sys/stat.h>
#define mkdir_win(path, mode) mkdir(path, mode)
#endif

enum class LogLevel {
    DEBUG,
    INFO,
    WARN,
    LOG_ERROR
};

struct LogConfig {
    bool log_enable = true;
    LogLevel log_level = LogLevel::INFO;
    std::string log_path = "./log/";
};

class Logger {
private:
    LogConfig config;
    std::ofstream log_file;
    std::mutex mutex;
    std::string name;
    std::string buffer;
    const size_t FLUSH_THRESHOLD = 4096;

    std::string getTimestamp() {
        auto now = std::chrono::system_clock::now();
        std::time_t time_now = std::chrono::system_clock::to_time_t(now);
        char buf[256];
        std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", std::localtime(&time_now));
        return std::string(buf);
    }

    std::string getLevelStr(LogLevel level) {
        switch (level) {
            case LogLevel::DEBUG: return "DEBUG";
            case LogLevel::INFO:  return "INFO";
            case LogLevel::WARN:  return "WARN";
            case LogLevel::LOG_ERROR: return "ERROR";
            default: return "UNKNOWN";
        }
    }

    bool createDir(const std::string& path) {
        size_t pos = 0;
        std::string dir;
        if (path.back() == '/') {
            dir = path.substr(0, path.size() - 1);
        } else {
            dir = path;
        }

        while ((pos = dir.find('/', pos + 1)) != std::string::npos) {
            std::string subdir = dir.substr(0, pos);
            if (subdir.empty()) continue;
#ifdef _WIN32
            mkdir_win(subdir.c_str());
#else
            mkdir_win(subdir.c_str(), 0755);
#endif
        }
#ifdef _WIN32
        return mkdir_win(dir.c_str()) == 0 || errno == EEXIST;
#else
        return mkdir_win(dir.c_str(), 0755) == 0 || errno == EEXIST;
#endif
    }

    std::string getLogFileName() {
        auto now = std::chrono::system_clock::now();
        std::time_t time_now = std::chrono::system_clock::to_time_t(now);
        char buf[256];
        std::strftime(buf, sizeof(buf), "nat_%Y%m%d.log", std::localtime(&time_now));
        return config.log_path + buf;
    }

    void flushBuffer() {
        if (buffer.empty()) return;
        log_file << buffer;
        buffer.clear();
        log_file.flush();
    }

public:
    Logger(const std::string& name_) : name(name_) {}

    void init(const LogConfig& cfg) {
        config = cfg;
        g_log_enabled.store(config.log_enable);
        g_log_level.store((int)config.log_level);

        if (config.log_enable) {
            createDir(config.log_path);
            std::string filename = getLogFileName();
            log_file.open(filename, std::ios::app | std::ios::out);
            if (!log_file.is_open()) {
                std::cerr << "[Logger] Failed to open log file: " << filename << std::endl;
            }
        }
    }

    void close() {
        if (log_file.is_open()) {
            flushBuffer();
            log_file.close();
        }
    }

    void log(LogLevel level, const std::string& module, const std::string& message) {
        if (!config.log_enable || level < config.log_level) {
            return;
        }

        std::string log_str = "[" + getTimestamp() + "][" + getLevelStr(level) + "][" + module + "][" + message + "]\n";

        std::lock_guard<std::mutex> lock(mutex);

        if (level >= LogLevel::WARN) {
            std::cerr << log_str;
        } else {
            std::cout << log_str;
        }

        if (log_file.is_open()) {
            buffer += log_str;
            if (buffer.size() >= FLUSH_THRESHOLD || level >= LogLevel::INFO) {
                flushBuffer();
            }
        }
    }

    void debug(const std::string& module, const std::string& message) { log(LogLevel::DEBUG, module, message); }
    void info(const std::string& module, const std::string& message) { log(LogLevel::INFO, module, message); }
    void warn(const std::string& module, const std::string& message) { log(LogLevel::WARN, module, message); }
    void error(const std::string& module, const std::string& message) { log(LogLevel::LOG_ERROR, module, message); }
};

extern Logger* g_logger;

#define MOD_SERVER_MAIN       "Server_Main"
#define MOD_SERVER_EPOLL      "Server_Epoll"
#define MOD_SERVER_SSL        "Server_SSL"
#define MOD_SERVER_AUTH       "Server_Auth"
#define MOD_SERVER_HEARTBEAT  "Server_Heartbeat"
#define MOD_SERVER_MAPPORT    "Server_MapPort"
#define MOD_SERVER_FORWARD    "Server_Forward"

#define MOD_CLIENT_MAIN       "Client_Main"
#define MOD_CLIENT_SSL        "Client_SSL"
#define MOD_CLIENT_AUTH       "Client_Auth"
#define MOD_CLIENT_HEARTBEAT  "Client_Heartbeat"
#define MOD_CLIENT_LOCALPORT  "Client_LocalPort"
#define MOD_CLIENT_RECONNECT  "Client_Reconnect"

#define LOG_DEBUG_M(module, msg) do { if (g_log_enabled.load()) { if (g_logger) g_logger->debug(module, msg); } } while(0)
#define LOG_INFO_M(module, msg)  do { if (g_log_enabled.load()) { if (g_logger) g_logger->info(module, msg); } } while(0)
#define LOG_WARN_M(module, msg)  do { if (g_log_enabled.load()) { if (g_logger) g_logger->warn(module, msg); } } while(0)
#define LOG_ERROR_M(module, msg) do { if (g_log_enabled.load()) { if (g_logger) g_logger->error(module, msg); } } while(0)

#define LOG_DEBUG_FMT_M(module, fmt, ...) do { if (g_log_enabled.load()) { if (g_logger) { char buf[4096]; snprintf(buf, sizeof(buf), fmt, ##__VA_ARGS__); g_logger->debug(module, buf); } } } while(0)
#define LOG_INFO_FMT_M(module, fmt, ...)  do { if (g_log_enabled.load()) { if (g_logger) { char buf[4096]; snprintf(buf, sizeof(buf), fmt, ##__VA_ARGS__); g_logger->info(module, buf); } } } while(0)
#define LOG_WARN_FMT_M(module, fmt, ...)  do { if (g_log_enabled.load()) { if (g_logger) { char buf[4096]; snprintf(buf, sizeof(buf), fmt, ##__VA_ARGS__); g_logger->warn(module, buf); } } } while(0)
#define LOG_ERROR_FMT_M(module, fmt, ...) do { if (g_log_enabled.load()) { if (g_logger) { char buf[4096]; snprintf(buf, sizeof(buf), fmt, ##__VA_ARGS__); g_logger->error(module, buf); } } } while(0)

#ifdef CHIRENAT_CLIENT
#define MOD_DEFAULT MOD_CLIENT_MAIN
#else
#define MOD_DEFAULT MOD_SERVER_MAIN
#endif

#define LOG_DEBUG(msg) LOG_DEBUG_M(MOD_DEFAULT, msg)
#define LOG_INFO(msg)  LOG_INFO_M(MOD_DEFAULT, msg)
#define LOG_WARN(msg)  LOG_WARN_M(MOD_DEFAULT, msg)
#define LOG_ERROR(msg) LOG_ERROR_M(MOD_DEFAULT, msg)

#define LOG_DEBUG_FMT(fmt, ...) LOG_DEBUG_FMT_M(MOD_DEFAULT, fmt, ##__VA_ARGS__)
#define LOG_INFO_FMT(fmt, ...)  LOG_INFO_FMT_M(MOD_DEFAULT, fmt, ##__VA_ARGS__)
#define LOG_WARN_FMT(fmt, ...)  LOG_WARN_FMT_M(MOD_DEFAULT, fmt, ##__VA_ARGS__)
#define LOG_ERROR_FMT(fmt, ...) LOG_ERROR_FMT_M(MOD_DEFAULT, fmt, ##__VA_ARGS__)

#endif
