// Logging, mirroring ModInstaller.Native's Logger: nothing is logged until the host calls
// set_default_logging_callbacks (file under %APPDATA%\Vortex) or set_logging_callbacks.
#pragma once

#include "text.hpp"

#include <exception>

namespace fomod::logger
{
    // Microsoft.Extensions.Logging.LogLevel values
    enum class Level { Trace = 0, Debug = 1, Information = 2, Warning = 3, Error = 4, Critical = 5, None = 6 };

    using CallbackFn = int (*)(void *owner, int level, char16_t *message);

    void SetDefault();
    void SetCallback(void *owner, CallbackFn fn);
    void Dispose();
    void Log(Level level, uview caller, uview message);
    void External(int level, uview message); // log_message

    // The original's LoggerScope: "{caller} - Started" on creation, "{caller} - Finished" when
    // it ends (only for a `using` scope: finish = false otherwise).
    class Scope
    {
    public:
        explicit Scope(const char16_t *caller, bool finish = true);
        ~Scope();
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;

        void Parameters(uview p1);                    // "{caller} - Parameters: {p1}"
        void Message(uview message);                  // "{caller} - {message}"
        void Result(uview result);                    // "{caller} - Result: {result}"
        void Exception(const std::exception &e);      // "{caller} - Exception", then the exception
        void ExceptionText(uview describedException); // the same, for an exception already described

    private:
        const char16_t *m_caller;
        bool m_finish;
    };
}
