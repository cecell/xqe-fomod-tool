#include "plugins.hpp"

#include "archive.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace fomod::tools
{
    namespace fs = std::filesystem;

    namespace
    {
#ifdef _WIN32
        const char *const kExeName = "skqe.exe";

        struct Handle
        {
            HANDLE h = nullptr;
            ~Handle() { Close(); }
            void Close()
            {
                if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
                h = nullptr;
            }
        };

        // One argument, quoted the way CommandLineToArgvW reads it back.
        std::wstring Quoted(const std::wstring &arg)
        {
            std::wstring out = L"\"";
            std::size_t slashes = 0;
            for (wchar_t c : arg)
            {
                if (c == L'\\')
                {
                    ++slashes;
                    continue;
                }
                out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
                slashes = 0;
                out += c;
            }
            out.append(slashes * 2, L'\\');
            return out + L"\"";
        }

        std::optional<std::string> Run(const fs::path &exe, const std::vector<fs::path> &args)
        {
            std::wstring line = Quoted(exe.wstring());
            for (const auto &a : args) line += L" " + Quoted(a.wstring());
            Handle read, process;
            {
                // Children inherit every inheritable handle there is, so no two may start at once:
                // another child would keep this pipe open and the read below would wait for it.
                static std::mutex starting;
                const std::lock_guard lock(starting);
                SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
                Handle write, nul;
                if (!CreatePipe(&read.h, &write.h, &inherit, 1 << 16)) return std::nullopt;
                SetHandleInformation(read.h, HANDLE_FLAG_INHERIT, 0);
                nul.h = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
                STARTUPINFOW si{};
                si.cb = sizeof(si);
                si.dwFlags = STARTF_USESTDHANDLES;
                si.hStdInput = nul.h;
                si.hStdOutput = write.h;
                si.hStdError = nul.h;
                PROCESS_INFORMATION pi{};
                if (!CreateProcessW(exe.wstring().c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
                    return std::nullopt;
                CloseHandle(pi.hThread);
                process.h = pi.hProcess;
            }
            std::string out;
            char buffer[1 << 14];
            DWORD got = 0;
            while (::ReadFile(read.h, buffer, sizeof(buffer), &got, nullptr) && got > 0) out.append(buffer, got);
            WaitForSingleObject(process.h, INFINITE);
            DWORD code = 1;
            GetExitCodeProcess(process.h, &code);
            if (code != 0) return std::nullopt;
            return out;
        }

        fs::path OwnFolder()
        {
            std::wstring buffer(32768, L'\0');
            const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
            return n ? fs::path(buffer.substr(0, n)).parent_path() : fs::path();
        }

        std::vector<fs::path> SearchPath()
        {
            std::vector<fs::path> out;
            const DWORD n = GetEnvironmentVariableW(L"PATH", nullptr, 0);
            std::wstring all(n, L'\0');
            if (n) all.resize(GetEnvironmentVariableW(L"PATH", all.data(), n));
            std::size_t from = 0;
            while (from <= all.size())
            {
                auto to = all.find(L';', from);
                if (to == std::wstring::npos) to = all.size();
                if (to > from) out.emplace_back(all.substr(from, to - from));
                from = to + 1;
            }
            return out;
        }
#else
        const char *const kExeName = "skqe";

        std::optional<std::string> Run(const fs::path &exe, const std::vector<fs::path> &args)
        {
            int pipes[2];
#ifdef __linux__
            if (pipe2(pipes, O_CLOEXEC) != 0) return std::nullopt;
#else
            if (pipe(pipes) != 0) return std::nullopt;
            fcntl(pipes[0], F_SETFD, FD_CLOEXEC);
            fcntl(pipes[1], F_SETFD, FD_CLOEXEC);
#endif
            posix_spawn_file_actions_t actions;
            posix_spawn_file_actions_init(&actions);
            posix_spawn_file_actions_adddup2(&actions, pipes[1], STDOUT_FILENO);
            posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
            posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
            std::vector<std::string> text{exe.string()};
            for (const auto &a : args) text.push_back(a.string());
            std::vector<char *> argv;
            for (auto &t : text) argv.push_back(t.data());
            argv.push_back(nullptr);
            pid_t pid = 0;
            const int rc = posix_spawn(&pid, text[0].c_str(), &actions, nullptr, argv.data(), environ);
            posix_spawn_file_actions_destroy(&actions);
            close(pipes[1]);
            std::string out;
            if (rc == 0)
            {
                char buffer[1 << 14];
                ssize_t got;
                while ((got = ::read(pipes[0], buffer, sizeof(buffer))) > 0) out.append(buffer, static_cast<std::size_t>(got));
            }
            close(pipes[0]);
            if (rc != 0) return std::nullopt;
            int status = 0;
            waitpid(pid, &status, 0);
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return std::nullopt;
            return out;
        }

        fs::path OwnFolder()
        {
            std::error_code ec;
            const auto exe = fs::read_symlink("/proc/self/exe", ec);
            return ec ? fs::path() : exe.parent_path();
        }

        std::vector<fs::path> SearchPath()
        {
            std::vector<fs::path> out;
            const char *env = std::getenv("PATH");
            const std::string all = env ? env : "";
            std::size_t from = 0;
            while (from <= all.size())
            {
                auto to = all.find(':', from);
                if (to == std::string::npos) to = all.size();
                if (to > from) out.emplace_back(all.substr(from, to - from));
                from = to + 1;
            }
            return out;
        }
#endif

        bool IsProgram(const fs::path &p)
        {
            std::error_code ec;
            if (!fs::is_regular_file(p, ec)) return false;
#ifdef _WIN32
            return true;
#else
            return access(p.c_str(), X_OK) == 0;
#endif
        }

        std::optional<PluginFacts> Parse(const std::string &text)
        {
            const auto j = nlohmann::json::parse(text, nullptr, false);
            if (!j.is_object() || !j.contains("masters") || !j["masters"].is_array()) return std::nullopt;
            PluginFacts facts;
            for (const auto &m : j["masters"])
                if (m.is_object() && m.contains("name") && m["name"].is_string()) facts.masters.push_back(m["name"].get<std::string>());
            facts.light = j.contains("loads_light") && j["loads_light"].is_boolean() && j["loads_light"].get<bool>();
            return facts;
        }
    }

    std::optional<PluginReader> PluginReader::Find(const std::string &given, std::string &why)
    {
        std::error_code ec;
        PluginReader reader;
        if (!given.empty())
        {
            fs::path p = fs::u8path(given);
            if (fs::is_directory(p, ec)) p /= kExeName;
            if (!fs::is_regular_file(p, ec))
            {
                why = "there is no skqe at " + given;
                return std::nullopt;
            }
#ifdef _WIN32
            // Windows runs a batch file through cmd.exe, which reads commands in the names of a mod's files
            if (!EqualsIgnoreCase(FromPath(p.extension()), u".exe"))
            {
                why = given + " isn't an .exe: a batch file can't be given file names safely, so pass the real skqe.exe";
                return std::nullopt;
            }
#endif
            reader.m_exe = fs::absolute(p, ec);
            return reader;
        }
        std::vector<fs::path> folders{OwnFolder()};
        for (auto &p : SearchPath())
            if (p.is_absolute()) folders.push_back(std::move(p));
        bool script = false;
        for (const auto &f : folders)
        {
            if (f.empty()) continue;
            if (IsProgram(f / kExeName))
            {
                reader.m_exe = f / kExeName;
                return reader;
            }
#ifdef _WIN32
            script = script || fs::is_regular_file(f / "skqe.cmd", ec) || fs::is_regular_file(f / "skqe.bat", ec);
#endif
        }
        // a batch file can't be given file names safely, so one on PATH only gets a better message
        why = script ? "skqe on PATH is a batch file; pass the real one with --skqe <skqe.exe>"
                     : "skqe isn't next to fomod-tool or on PATH (https://github.com/cecell/skyrim-query-engine)";
        return std::nullopt;
    }

    std::map<fs::path, PluginFacts> PluginReader::Read(const std::vector<fs::path> &plugins) const
    {
        std::vector<std::optional<PluginFacts>> facts(plugins.size());
        std::atomic<std::size_t> next{0};
        const auto work = [&] {
            for (std::size_t i = next++; i < plugins.size(); i = next++)
            {
                std::error_code ec;
                if (const auto text = Run(m_exe, {"info", fs::absolute(plugins[i], ec), "--json"})) facts[i] = Parse(*text);
            }
        };
        const std::size_t count = std::min<std::size_t>(plugins.size(), std::clamp(std::thread::hardware_concurrency(), 2u, 16u));
        std::vector<std::thread> threads;
        for (std::size_t i = 1; i < count; ++i) threads.emplace_back(work);
        work();
        for (auto &t : threads) t.join();
        std::map<fs::path, PluginFacts> out;
        for (std::size_t i = 0; i < plugins.size(); ++i)
            if (facts[i]) out.emplace(plugins[i], std::move(*facts[i]));
        return out;
    }
}
