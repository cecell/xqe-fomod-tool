#include "logger.hpp"

#include "dotnet.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace fomod::logger
{
    namespace
    {
        enum class Mode { None, File, Callback };

        std::mutex g_mutex;
        Mode g_mode = Mode::None;
        void *g_owner = nullptr;
        CallbackFn g_callback = nullptr;
        std::ofstream g_file;

        const char *Letters(Level level)
        {
            switch (level)
            {
            case Level::Information: return "INFO";
            case Level::Warning: return "WARN";
            case Level::Error:
            case Level::Critical: return "ERRO";
            default: return "DEBG";
            }
        }

        std::filesystem::path LogFilePath()
        {
            std::filesystem::path base;
            if (const char *appdata = std::getenv("APPDATA"); appdata && *appdata)
                base = appdata;
            else if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
                base = xdg;
            else if (const char *home = std::getenv("HOME"); home && *home)
                base = std::filesystem::path(home) / ".config";
            else
                base = std::filesystem::temp_directory_path();
            return base / "Vortex" / "FOMOD.ModInstaller0.log";
        }

        // the original's categories: WrapperLogger types for a host logger, the factory's
        // category names for the default file
        enum class Source { Native, External };

        void Write(Level level, Source source, uview text)
        {
            void *owner = nullptr;
            CallbackFn callback = nullptr;
            {
                std::lock_guard lock(g_mutex);
                if (g_mode == Mode::Callback)
                {
                    owner = g_owner;
                    callback = g_callback;
                }
            }
            if (callback)
            {
                // called outside the lock: the host may log back into us
                ustr message = (source == Source::Native ? ustr(u"[FOMOD C# ] ") : ustr(u"[FOMOD C++] ")) + ustr(text);
                callback(owner, static_cast<int>(level), message.data());
                return;
            }
            std::lock_guard lock(g_mutex);
            if (g_mode == Mode::File && g_file && level >= Level::Information)
            {
                const auto now = std::chrono::system_clock::now();
                const std::time_t t = std::chrono::system_clock::to_time_t(now);
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
                std::tm tm{};
#ifdef _WIN32
                gmtime_s(&tm, &t);
#else
                gmtime_r(&t, &tm);
#endif
                char stamp[64];
                std::snprintf(stamp, sizeof stamp, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1,
                              tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<int>(ms));
                g_file << "[" << (source == Source::Native ? "C# " : "C++") << "] " << stamp << " [" << Letters(level) << "] " << Utf16ToUtf8(text) << "\n";
                g_file.flush();
            }
        }
    }

    void SetDefault()
    {
        std::lock_guard lock(g_mutex);
        if (g_file.is_open()) g_file.close();
        std::error_code ec;
        const auto path = LogFilePath();
        std::filesystem::create_directories(path.parent_path(), ec);
        g_file.open(path, std::ios::app);
        g_mode = Mode::File;
    }

    void SetCallback(void *owner, CallbackFn fn)
    {
        std::lock_guard lock(g_mutex);
        if (g_file.is_open()) g_file.close();
        g_owner = owner;
        g_callback = fn;
        g_mode = Mode::Callback;
    }

    void Dispose()
    {
        std::lock_guard lock(g_mutex);
        if (g_file.is_open()) g_file.close();
        g_mode = Mode::None;
        g_callback = nullptr;
        g_owner = nullptr;
    }

    void Log(Level level, uview caller, uview message)
    {
        Write(level, Source::Native, ustr(caller) + u" - " + ustr(message));
    }

    void External(int level, uview message)
    {
        if (level < 0 || level > 6) level = 2;
        Write(static_cast<Level>(level), Source::External, message);
    }

    Scope::Scope(const char16_t *caller, bool finish) : m_caller(caller), m_finish(finish)
    {
        Log(Level::Information, m_caller, u"Started");
    }

    Scope::~Scope()
    {
        if (m_finish) Log(Level::Information, m_caller, u"Finished");
    }

    void Scope::Parameters(uview p1)
    {
        Log(Level::Information, m_caller, u"Parameters: " + ustr(p1));
    }

    void Scope::Message(uview message)
    {
        Log(Level::Information, m_caller, message);
    }

    void Scope::Result(uview result)
    {
        Log(Level::Information, m_caller, u"Result: " + ustr(result));
    }

    void Scope::Exception(const std::exception &e)
    {
        ExceptionText(DescribeException(e));
    }

    void Scope::ExceptionText(uview describedException)
    {
        // CallbackLogger appends Environment.NewLine + exception.ToString() to the message
#ifdef _WIN32
        const char16_t *newline = u"\r\n";
#else
        const char16_t *newline = u"\n";
#endif
        Log(Level::Error, m_caller, u"Exception" + ustr(newline) + ustr(describedException));
    }
}
