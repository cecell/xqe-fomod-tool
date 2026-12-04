// fomod-test: runs the shared install test cases (tests/data/Shared, from Vortex's
// fomod-installer repository) and the TestSupported cases against a ModInstaller.Native
// library loaded at run time, so the same suite checks the C++ build and the .NET reference build.
//
//   fomod-test --lib <ModInstaller.Native.dll|.so> --data tests/data
//              [--cases <dir of synthetic cases>] [--record <out.jsonl>] [--filter <text>]
//
// The UI callbacks behave like test/ModInstaller.Native.Tests/Utils/ModInstallerWrapper.cs.
// --record writes every callback payload and result per test, for byte-level comparison
// of two libraries (tests/compare_records.py).
#include "archive.hpp"
#include "dotnet.hpp"
#include "json.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#ifndef _WIN32
#define __cdecl
#endif
#include "ModInstaller.Native.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <set>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>

using namespace fomod;
using namespace ModInstaller::Native;

namespace
{
    // ---- library ----------------------------------------------------------------------
    struct Lib
    {
        void *(__cdecl *common_alloc)(size_t);
        int32_t(__cdecl *common_alloc_alive_count)();
        void(__cdecl *common_dealloc)(param_ptr *);
        decltype(&ModInstaller::Native::create_handler) create_handler;
        decltype(&ModInstaller::Native::dispose_handler) dispose_handler;
        decltype(&ModInstaller::Native::install) install;
        decltype(&ModInstaller::Native::test_supported) test_supported;
        decltype(&ModInstaller::Native::set_file_system_callbacks) set_file_system_callbacks;
    } g_lib;

    void *LoadSymbol(void *module, const char *name)
    {
#ifdef _WIN32
        void *p = reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(module), name));
#else
        void *p = dlsym(module, name);
#endif
        if (!p) throw std::runtime_error(std::string("missing export ") + name);
        return p;
    }

    void LoadLib(const std::string &path)
    {
#ifdef _WIN32
        const ustr w = Utf8ToUtf16(path);
        void *m = LoadLibraryW(reinterpret_cast<const wchar_t *>(w.c_str()));
        if (!m) throw std::runtime_error("cannot load " + path + " (error " + std::to_string(GetLastError()) + ")");
#else
        void *m = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!m) throw std::runtime_error(std::string("cannot load ") + path + ": " + dlerror());
#endif
        g_lib.common_alloc = reinterpret_cast<decltype(g_lib.common_alloc)>(LoadSymbol(m, "common_alloc"));
        g_lib.common_alloc_alive_count = reinterpret_cast<decltype(g_lib.common_alloc_alive_count)>(LoadSymbol(m, "common_alloc_alive_count"));
        g_lib.common_dealloc = reinterpret_cast<decltype(g_lib.common_dealloc)>(LoadSymbol(m, "common_dealloc"));
        g_lib.create_handler = reinterpret_cast<decltype(g_lib.create_handler)>(LoadSymbol(m, "create_handler"));
        g_lib.dispose_handler = reinterpret_cast<decltype(g_lib.dispose_handler)>(LoadSymbol(m, "dispose_handler"));
        g_lib.install = reinterpret_cast<decltype(g_lib.install)>(LoadSymbol(m, "install"));
        g_lib.test_supported = reinterpret_cast<decltype(g_lib.test_supported)>(LoadSymbol(m, "test_supported"));
        g_lib.set_file_system_callbacks = reinterpret_cast<decltype(g_lib.set_file_system_callbacks)>(LoadSymbol(m, "set_file_system_callbacks"));
    }

    // allocations handed to the library use the library's allocator
    char16_t *Copy(uview s)
    {
        auto *p = static_cast<char16_t *>(g_lib.common_alloc((s.size() + 1) * 2));
        std::memcpy(p, s.data(), s.size() * 2);
        p[s.size()] = 0;
        return p;
    }

    template <typename T, typename... A>
    T *Make(A... a)
    {
        void *mem = g_lib.common_alloc(sizeof(T));
        return new (mem) T{a...};
    }

    return_value_void *VoidOk() { return Make<return_value_void>(nullptr); }

    // Consumes a result the library returned.
    struct Taken
    {
        bool ok = true;
        nstr value;
        ustr error;
    };

    template <typename R>
    Taken TakeStringish(R *r)
    {
        Taken t;
        if (!r)
        {
            t.ok = false;
            t.error = u"null result";
            return t;
        }
        if (r->error)
        {
            t.ok = false;
            t.error = ustr(r->error);
            g_lib.common_dealloc(r->error);
        }
        if constexpr (requires { r->value; })
        {
            if (r->value)
            {
                if constexpr (std::is_same_v<std::remove_cv_t<std::remove_pointer_t<decltype(r->value)>>, char16_t>)
                    t.value = ustr(r->value);
                if constexpr (!std::is_same_v<std::remove_cv_t<std::remove_pointer_t<decltype(r->value)>>, void>)
                    g_lib.common_dealloc(r->value);
            }
        }
        g_lib.common_dealloc(r);
        return t;
    }

    std::string U8(uview s) { return Utf16ToUtf8(s); }

    // ---- test case -----------------------------------------------------------------------
    struct Choice
    {
        int stepId, groupId;
        std::vector<int> pluginIds;
    };

    struct TestCase
    {
        std::string name;
        std::string game;
        std::filesystem::path archive;
        std::vector<ustr> stopPatterns;
        nstr pluginPath;
        ustr appVersion = u"1.0.0", gameVersion, extenderVersion;
        std::vector<ustr> installedPlugins;
        std::optional<std::vector<Choice>> dialogChoices;
        std::optional<json> preset;
        bool preselect = false;
        bool validate = true;
        std::string expectedMessage = "Installation successful";
        std::optional<json> expectedInstructions;
        std::optional<std::string> expectedError; // substring of the error
    };

    // ---- harness (ModInstallerWrapper) -----------------------------------------------------
    struct Harness
    {
        const TestCase *tc = nullptr;
        const tools::ModArchive *archive = nullptr;
        json events = json::array();
        std::mutex mutex;

        param_ptr *callbackHandler = nullptr;
        void(__cdecl *select)(param_ptr *, param_int, param_int, param_json *, return_value_void *) = nullptr;
        void(__cdecl *cont)(param_ptr *, param_bool, param_int, return_value_void *) = nullptr;
        void(__cdecl *cancel)(param_ptr *, return_value_void *) = nullptr;
        bool dialogInProgress = false;
        int pendingStep = -2;

        std::mutex doneMutex;
        std::condition_variable doneCv;
        bool done = false;
        Taken result;

        void Record(json e)
        {
            std::lock_guard lock(mutex);
            events.push_back(std::move(e));
        }
    };

    Harness &H(param_ptr *p) { return *static_cast<Harness *>(p); }

    return_value_data *__cdecl ReadFileContent(param_ptr *h, param_string *pPath, param_int offset, param_int length)
    {
        auto &harness = H(h);
        const ustr p(pPath);
        harness.Record({{"cb", "ReadFileContent"}, {"path", U8(p)}, {"offset", offset}, {"length", length}});
        const auto *entry = harness.archive->Find(p);
        if (!entry) return Make<return_value_data>(nullptr, nullptr, 0);
        int len = length == -1 ? static_cast<int>(entry->data.size()) - offset : length;
        len = std::max(0, std::min(len, static_cast<int>(entry->data.size()) - offset));
        auto *buf = static_cast<uint8_t *>(g_lib.common_alloc(static_cast<size_t>(std::max(len, 1))));
        if (len > 0) std::memcpy(buf, entry->data.data() + offset, static_cast<size_t>(len));
        return Make<return_value_data>(nullptr, buf, len);
    }

    return_value_json *__cdecl ReadDirectoryFileList(param_ptr *, param_string *, param_string *, param_int)
    {
        return Make<return_value_json>(nullptr, Copy(u"[]"));
    }

    return_value_json *__cdecl ReadDirectoryList(param_ptr *, param_string *)
    {
        return Make<return_value_json>(nullptr, Copy(u"[]"));
    }

    return_value_json *__cdecl PluginsGetAll(param_ptr *h, param_bool activeOnly)
    {
        auto &harness = H(h);
        harness.Record({{"cb", "PluginsGetAll"}, {"activeOnly", activeOnly == 1}});
        JsonWriter w;
        w.BeginArray();
        for (const auto &p : harness.tc->installedPlugins) w.String(uview(p));
        w.EndArray();
        return Make<return_value_json>(nullptr, Copy(w.Str()));
    }

    return_value_string *__cdecl GetAppVersion(param_ptr *h)
    {
        H(h).Record({{"cb", "GetAppVersion"}});
        return Make<return_value_string>(nullptr, Copy(H(h).tc->appVersion));
    }

    return_value_string *__cdecl GetGameVersion(param_ptr *h)
    {
        H(h).Record({{"cb", "GetCurrentGameVersion"}});
        return Make<return_value_string>(nullptr, Copy(H(h).tc->gameVersion));
    }

    return_value_string *__cdecl GetExtenderVersion(param_ptr *h, param_string *ext)
    {
        H(h).Record({{"cb", "GetExtenderVersion"}, {"extender", U8(ustr(ext))}});
        return Make<return_value_string>(nullptr, Copy(H(h).tc->extenderVersion));
    }

    return_value_void *__cdecl StartDialog(param_ptr *h, param_string *name, param_json *image, param_ptr *ctx,
                                           void(__cdecl *select)(param_ptr *, param_int, param_int, param_json *, return_value_void *),
                                           void(__cdecl *cont)(param_ptr *, param_bool, param_int, return_value_void *),
                                           void(__cdecl *cancel)(param_ptr *, return_value_void *))
    {
        auto &harness = H(h);
        harness.Record({{"cb", "StartDialog"}, {"name", U8(ustr(name))}, {"image", U8(ustr(image))}});
        harness.callbackHandler = ctx;
        harness.select = select;
        harness.cont = cont;
        harness.cancel = cancel;
        return VoidOk();
    }

    return_value_void *__cdecl EndDialog(param_ptr *h)
    {
        auto &harness = H(h);
        harness.Record({{"cb", "EndDialog"}});
        harness.callbackHandler = nullptr;
        harness.select = nullptr;
        harness.cont = nullptr;
        harness.cancel = nullptr;
        return VoidOk();
    }

    return_value_void *__cdecl UpdateState(param_ptr *h, param_json *steps, param_int current)
    {
        auto &harness = H(h);
        harness.Record({{"cb", "UpdateState"}, {"current", current}, {"steps", U8(ustr(steps))}});
        if (harness.dialogInProgress)
        {
            // ModInstallerWrapper ignores nested updates, which leaves multi-step dialogs
            // stuck; remember the step and drive it once the outer call returns.
            harness.pendingStep = current;
            return VoidOk();
        }
        if (!harness.callbackHandler) return Make<return_value_void>(Copy(u"System.NotSupportedException"));
        if (!harness.tc->dialogChoices)
        {
            harness.cont(harness.callbackHandler, 1, current, VoidOk());
        }
        else if (!harness.tc->dialogChoices->empty())
        {
            const Choice *choice = nullptr;
            for (const auto &c : *harness.tc->dialogChoices)
                if (c.stepId == current)
                {
                    choice = &c;
                    break;
                }
            if (!choice)
            {
                // (ModInstallerWrapper would throw here and stall the install)
                harness.cont(harness.callbackHandler, 1, current, VoidOk());
                return VoidOk();
            }
            JsonWriter w;
            w.BeginArray();
            for (int id : choice->pluginIds) w.Number(id);
            w.EndArray();
            ustr ids = w.Str();
            harness.dialogInProgress = true;
            harness.pendingStep = -2;
            harness.select(harness.callbackHandler, choice->stepId, choice->groupId, ids.data(), VoidOk());
            harness.cont(harness.callbackHandler, 1, current, VoidOk());
            // later steps reported while we were inside the callbacks
            while (harness.pendingStep >= 0 && harness.cont)
            {
                const int step = harness.pendingStep;
                harness.pendingStep = -2;
                for (const auto &c : *harness.tc->dialogChoices)
                    if (c.stepId == step && harness.select)
                    {
                        JsonWriter w2;
                        w2.BeginArray();
                        for (int id : c.pluginIds) w2.Number(id);
                        w2.EndArray();
                        ustr ids2 = w2.Str();
                        harness.select(harness.callbackHandler, c.stepId, c.groupId, ids2.data(), VoidOk());
                    }
                if (harness.cont) harness.cont(harness.callbackHandler, 1, step, VoidOk());
            }
            harness.dialogInProgress = false;
        }
        return VoidOk();
    }

    void __cdecl InstallCallback(param_ptr *h, return_value_json *result)
    {
        auto &harness = H(h);
        Taken t = TakeStringish(result);
        {
            std::lock_guard lock(harness.doneMutex);
            harness.result = std::move(t);
            harness.done = true;
        }
        harness.doneCv.notify_all();
    }

    // ---- comparison -------------------------------------------------------------------
    ustr Sep(ustr s)
    {
        s = Replace(s, u'/', path::DirectorySeparatorChar);
        return Replace(s, u'\\', path::DirectorySeparatorChar);
    }

    std::string InstructionKey(const json &i, bool normalizeSeparators)
    {
        const auto str = [&](const char *k) -> std::string {
            if (!i.contains(k) || i[k].is_null()) return "<null>";
            ustr v = Utf8ToUtf16(i[k].get<std::string>());
            if (normalizeSeparators && (std::string(k) == "source" || std::string(k) == "destination")) v = Sep(v);
            return U8(v);
        };
        const long long priority = i.contains("priority") && i["priority"].is_number() ? i["priority"].get<long long>() : 0;
        return str("type") + " | " + str("source") + " | " + str("destination") + " | " + str("section") + " | " + str("key") +
               " | " + str("value") + " | " + std::to_string(priority);
    }

    // ---- loading test data -------------------------------------------------------------------
    std::vector<ustr> Strings(const json &j)
    {
        std::vector<ustr> out;
        for (const auto &s : j) out.push_back(Utf8ToUtf16(s.get<std::string>()));
        return out;
    }

    void ParseCaseFields(TestCase &tc, const json &c)
    {
        if (c.contains("pluginPath")) tc.pluginPath = c["pluginPath"].is_null() ? nstr() : nstr(Utf8ToUtf16(c["pluginPath"].get<std::string>()));
        if (c.contains("appVersion")) tc.appVersion = Utf8ToUtf16(c["appVersion"].get<std::string>());
        if (c.contains("gameVersion")) tc.gameVersion = Utf8ToUtf16(c["gameVersion"].get<std::string>());
        if (c.contains("extenderVersion")) tc.extenderVersion = Utf8ToUtf16(c["extenderVersion"].get<std::string>());
        if (c.contains("installedPlugins")) tc.installedPlugins = Strings(c["installedPlugins"]);
        if (c.contains("dialogChoices") && !c["dialogChoices"].is_null())
        {
            std::vector<Choice> choices;
            for (const auto &d : c["dialogChoices"])
                choices.push_back(Choice{d["stepId"].get<int>(), d["groupId"].get<int>(), d["pluginIds"].get<std::vector<int>>()});
            tc.dialogChoices = choices;
        }
        if (c.contains("preset") && !c["preset"].is_null()) tc.preset = c["preset"];
        if (c.contains("preselect")) tc.preselect = c["preselect"].get<bool>();
        if (c.contains("validate")) tc.validate = c["validate"].get<bool>();
        if (c.contains("expectedMessage")) tc.expectedMessage = c["expectedMessage"].get<std::string>();
        if (c.contains("expectedInstructions")) tc.expectedInstructions = c["expectedInstructions"];
        if (c.contains("expectedError")) tc.expectedError = c["expectedError"].get<std::string>();
        if (c.contains("stopPatterns")) tc.stopPatterns = Strings(c["stopPatterns"]);
    }

    std::vector<TestCase> LoadShared(const std::filesystem::path &data)
    {
        // the files ModInstaller.Native.Tests runs (C# script and FalloutNV cases need .NET)
        const char *files[] = {"skyrim.json", "fallout4.json", "fomod-compliance.json"};
        std::vector<TestCase> out;
        for (const char *f : files)
        {
            auto bytes = tools::ReadFile(data / "Shared" / f);
            if (!bytes) throw std::runtime_error(std::string("cannot read ") + f);
            const json j = json::parse(std::string(bytes->begin(), bytes->end()));
            for (const auto &c : j["testCases"])
            {
                TestCase tc;
                tc.name = c["name"].get<std::string>();
                tc.game = j["game"].get<std::string>();
                tc.stopPatterns = Strings(j["stopPatterns"]);
                const std::string archive = c["archiveFile"].get<std::string>();
                tc.archive = data / "Data" / std::filesystem::u8path(tc.game) / std::filesystem::u8path(archive);
                if (!std::filesystem::exists(tc.archive)) tc.archive = data / "Data" / std::filesystem::u8path(archive);
                ParseCaseFields(tc, c);
                out.push_back(std::move(tc));
            }
        }
        return out;
    }

    // synthetic cases: <dir>/<case>/case.json + <dir>/<case>/archive/...
    std::vector<TestCase> LoadSynthetic(const std::filesystem::path &dir)
    {
        std::vector<TestCase> out;
        std::vector<std::filesystem::path> dirs;
        for (const auto &e : std::filesystem::directory_iterator(dir))
            if (e.is_directory()) dirs.push_back(e.path());
        std::sort(dirs.begin(), dirs.end());
        for (const auto &d : dirs)
        {
            auto bytes = tools::ReadFile(d / "case.json");
            if (!bytes) continue;
            const json j = json::parse(std::string(bytes->begin(), bytes->end()));
            const json variants = j.contains("variants") ? j["variants"] : json::array({json::object()});
            for (const auto &v : variants)
            {
                TestCase tc;
                tc.game = "synthetic";
                tc.archive = d / "archive";
                ParseCaseFields(tc, j);
                ParseCaseFields(tc, v);
                tc.name = d.filename().string() + (v.contains("name") ? " / " + v["name"].get<std::string>() : "");
                out.push_back(std::move(tc));
            }
        }
        return out;
    }

    // ---- running -------------------------------------------------------------------------
    struct Outcome
    {
        bool pass = true;
        std::vector<std::string> failures;
        json record;
    };

    void Fail(Outcome &o, std::string why)
    {
        o.pass = false;
        o.failures.push_back(std::move(why));
    }

    Outcome RunInstall(const TestCase &tc)
    {
        Outcome o;
        const auto archive = tools::ModArchive::Open(tc.archive);
        Harness harness;
        harness.tc = &tc;
        harness.archive = &archive;

        if (g_lib.set_file_system_callbacks(&harness, &ReadFileContent, &ReadDirectoryFileList, &ReadDirectoryList) != 0)
        {
            Fail(o, "set_file_system_callbacks failed");
            return o;
        }
        return_value_ptr *created = g_lib.create_handler(&harness, &PluginsGetAll, &GetAppVersion, &GetGameVersion,
                                                         &GetExtenderVersion, &StartDialog, &EndDialog, &UpdateState);
        if (created->error)
        {
            Fail(o, "create_handler: " + U8(ustr(created->error)));
            g_lib.common_dealloc(created->error);
            g_lib.common_dealloc(created);
            return o;
        }
        void *handle = created->value;
        g_lib.common_dealloc(created);

        const int aliveBefore = g_lib.common_alloc_alive_count();
        JsonWriter files;
        files.BeginArray();
        for (const auto &e : archive.Entries()) files.String(uview(e.name));
        files.EndArray();
        JsonWriter stops;
        stops.BeginArray();
        for (const auto &s : tc.stopPatterns) stops.String(uview(s));
        stops.EndArray();
        char16_t *pFiles = Copy(files.Str());
        char16_t *pStops = Copy(stops.Str());
        char16_t *pPlugin = tc.pluginPath ? Copy(*tc.pluginPath) : nullptr;
        char16_t *pScript = Copy(u"");
        char16_t *pPreset = tc.preset ? Copy(Utf8ToUtf16(tc.preset->dump())) : nullptr;
        const int allocated = (pPlugin ? 1 : 0) + (pPreset ? 1 : 0) + 3;
        if (g_lib.common_alloc_alive_count() - aliveBefore != allocated)
            Fail(o, "alive count before install: expected " + std::to_string(aliveBefore + allocated) + ", got " +
                        std::to_string(g_lib.common_alloc_alive_count()));

        Taken async = TakeStringish(g_lib.install(handle, pFiles, pStops, pPlugin, pScript, pPreset, tc.preselect ? 1 : 0,
                                                  tc.validate ? 1 : 0, &harness, &InstallCallback));
        if (!async.ok)
        {
            harness.result = async;
            harness.done = true;
        }
        {
            std::unique_lock lock(harness.doneMutex);
            if (!harness.doneCv.wait_for(lock, std::chrono::seconds(30), [&] { return harness.done; }))
            {
                Fail(o, "install did not complete within 30 s");
                return o; // leak on purpose: the library may still call back
            }
        }
        g_lib.common_dealloc(pFiles);
        g_lib.common_dealloc(pStops);
        if (pPlugin) g_lib.common_dealloc(pPlugin);
        g_lib.common_dealloc(pScript);
        if (pPreset) g_lib.common_dealloc(pPreset);

        Taken disposed = TakeStringish(g_lib.dispose_handler(handle));
        if (!disposed.ok) Fail(o, "dispose_handler: " + U8(disposed.error));
        if (g_lib.common_alloc_alive_count() != aliveBefore)
            Fail(o, "leak: " + std::to_string(g_lib.common_alloc_alive_count() - aliveBefore) + " allocation(s) still alive");

        // record
        o.record = {{"test", tc.name}, {"events", harness.events}};
        if (harness.result.ok)
            o.record["result"] = harness.result.value ? U8(*harness.result.value) : "null";
        else
            o.record["error"] = U8(harness.result.error);

        // verify
        if (tc.expectedError)
        {
            if (harness.result.ok) Fail(o, "expected an error containing '" + *tc.expectedError + "'");
            else if (U8(harness.result.error).find(*tc.expectedError) == std::string::npos)
                Fail(o, "error does not contain '" + *tc.expectedError + "': " + U8(harness.result.error));
            return o;
        }
        if (!harness.result.ok)
        {
            Fail(o, "install failed: " + U8(harness.result.error));
            return o;
        }
        if (!harness.result.value)
        {
            Fail(o, "install returned null (cancelled)");
            return o;
        }
        if (!tc.expectedInstructions) return o; // differential-only case
        const json actual = json::parse(U8(*harness.result.value));
        if (actual.value("message", "") != tc.expectedMessage)
            Fail(o, "message: expected '" + tc.expectedMessage + "', got '" + actual.value("message", "") + "'");
        std::multiset<std::string> want, got;
        for (const auto &i : *tc.expectedInstructions) want.insert(InstructionKey(i, true));
        for (const auto &i : actual["instructions"]) got.insert(InstructionKey(i, false));
        if (want != got)
        {
            std::vector<std::string> missing, extra;
            std::set_difference(want.begin(), want.end(), got.begin(), got.end(), std::back_inserter(missing));
            std::set_difference(got.begin(), got.end(), want.begin(), want.end(), std::back_inserter(extra));
            std::string why = "instructions differ (" + std::to_string(want.size()) + " expected, " + std::to_string(got.size()) + " actual)";
            for (std::size_t i = 0; i < std::min<std::size_t>(missing.size(), 5); ++i) why += "\n      missing: " + missing[i];
            for (std::size_t i = 0; i < std::min<std::size_t>(extra.size(), 5); ++i) why += "\n      extra:   " + extra[i];
            Fail(o, why);
        }
        return o;
    }

    // TestSupportDataSource (BasicData, XmlData, LiteData)
    struct SupportCase
    {
        std::vector<std::string> files, allowed;
        bool supported;
        std::vector<std::string> required;
    };

    std::vector<SupportCase> SupportCases()
    {
        return {
            {{"test.esm", "test.esp"}, {"Basic"}, true, {}},
            {{}, {"CSharpScript"}, false, {}},
            {{}, {"XmlScript"}, false, {}},
            {{"test.esm", "test.esp"}, {"XmlScript"}, false, {}},
            {{"test.esm", "test.esp", "script.xml"}, {"XmlScript"}, false, {}},
            {{"test.esm", "test.esp", "fomod/script.xml"}, {"XmlScript"}, true, {"fomod/script.xml", "fomod/script.xml"}},
            {{"test.esm", "test.esp", "ModuleConfig.xml"}, {"XmlScript"}, false, {}},
            {{"test.esm", "test.esp", "fomod/ModuleConfig.xml"}, {"XmlScript"}, true, {"fomod/ModuleConfig.xml", "fomod/ModuleConfig.xml"}},
            {{"test.esm", "test.esp", "script.xml", "ModuleConfig.xml"}, {"XmlScript"}, false, {}},
            {{"test.esm", "test.esp", "fomod/script.xml", "fomod/ModuleConfig.xml"},
             {"XmlScript"},
             true,
             {"fomod/script.xml", "fomod/ModuleConfig.xml", "fomod/script.xml", "fomod/ModuleConfig.xml"}},
            {{"test.esm", "test.esp", "script"}, {"XmlScript"}, false, {}},
            {{"test.esm", "test.esp", "script.txt"}, {"XmlScript"}, false, {}},
            {{"test.esm", "test.esp"}, {}, false, {}},
            {{}, {}, false, {}},
            {{"test.esm", "test.esp"}, {"CSharpScript"}, false, {}},
            // extra coverage
            {{"Data/fomod/screenshot.PNG", "Data/fomod/ModuleConfig.xml", "readme.TXT", "a.xsd"}, {"XmlScript", "Basic"}, true,
             {"Data/fomod/ModuleConfig.xml", "a.xsd", "Data/fomod/ModuleConfig.xml"}},
        };
    }

    Outcome RunSupported(const SupportCase &c, json &record)
    {
        Outcome o;
        const auto sep = [](const std::string &s) { return U8(Sep(Utf8ToUtf16(s))); };
        JsonWriter files, allowed;
        files.BeginArray();
        for (const auto &f : c.files) files.String(Utf8ToUtf16(sep(f)));
        files.EndArray();
        allowed.BeginArray();
        for (const auto &a : c.allowed) allowed.String(Utf8ToUtf16(a));
        allowed.EndArray();
        const int before = g_lib.common_alloc_alive_count();
        char16_t *pFiles = Copy(files.Str());
        char16_t *pAllowed = Copy(allowed.Str());
        Taken t = TakeStringish(g_lib.test_supported(pFiles, pAllowed));
        g_lib.common_dealloc(pFiles);
        g_lib.common_dealloc(pAllowed);
        if (g_lib.common_alloc_alive_count() != before) Fail(o, "leak in test_supported");
        record = {{"files", c.files}, {"allowed", c.allowed}, {"ok", t.ok}, {"value", t.value ? U8(*t.value) : ""}, {"error", U8(t.error)}};
        if (!t.ok)
        {
            Fail(o, "error: " + U8(t.error));
            return o;
        }
        const json r = json::parse(U8(*t.value));
        if (r["supported"].get<bool>() != c.supported) Fail(o, "supported: expected " + std::string(c.supported ? "true" : "false"));
        std::vector<std::string> want, got;
        for (const auto &f : c.required) want.push_back(sep(f));
        for (const auto &f : r["requiredFiles"]) got.push_back(f.get<std::string>());
        std::sort(want.begin(), want.end());
        std::sort(got.begin(), got.end());
        if (want != got) Fail(o, "requiredFiles: expected " + json(want).dump() + ", got " + json(got).dump());
        return o;
    }
}

int main(int argc, char **argv)
{
    std::string libPath, dataPath, casesPath, recordPath, filter;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--lib" && i + 1 < argc) libPath = argv[++i];
        else if (a == "--data" && i + 1 < argc) dataPath = argv[++i];
        else if (a == "--cases" && i + 1 < argc) casesPath = argv[++i];
        else if (a == "--record" && i + 1 < argc) recordPath = argv[++i];
        else if (a == "--filter" && i + 1 < argc) filter = argv[++i];
        else
        {
            std::cerr << "usage: fomod-test --lib <library> --data <tests/data> [--cases <dir>] [--record <file>] [--filter <text>]\n";
            return 2;
        }
    }
    if (libPath.empty() || (dataPath.empty() && casesPath.empty()))
    {
        std::cerr << "fomod-test: --lib and --data (or --cases) are required\n";
        return 2;
    }
    try
    {
        LoadLib(libPath);
        std::ofstream record;
        if (!recordPath.empty()) record.open(std::filesystem::u8path(recordPath), std::ios::binary | std::ios::trunc);

        int passed = 0, failed = 0;
        const auto report = [&](const std::string &name, const Outcome &o) {
            if (o.pass)
            {
                ++passed;
                std::cout << "  PASS  " << name << "\n";
            }
            else
            {
                ++failed;
                std::cout << "  FAIL  " << name << "\n";
                for (const auto &f : o.failures) std::cout << "      " << f << "\n";
            }
        };

        std::cout << "test_supported\n";
        int n = 0;
        for (const auto &c : SupportCases())
        {
            json rec;
            const Outcome o = RunSupported(c, rec);
            const std::string name = "supported #" + std::to_string(n++) + " " + json(c.files).dump() + " " + json(c.allowed).dump();
            if (record.is_open()) record << json{{"test", name}, {"supported", rec}}.dump() << "\n";
            report(name, o);
        }

        std::vector<TestCase> cases;
        if (!dataPath.empty())
        {
            auto shared = LoadShared(std::filesystem::u8path(dataPath));
            cases.insert(cases.end(), shared.begin(), shared.end());
        }
        if (!casesPath.empty())
        {
            auto synthetic = LoadSynthetic(std::filesystem::u8path(casesPath));
            cases.insert(cases.end(), synthetic.begin(), synthetic.end());
        }
        std::cout << "install\n";
        for (const auto &tc : cases)
        {
            const std::string name = tc.game + ": " + tc.name;
            if (!filter.empty() && name.find(filter) == std::string::npos) continue;
            Outcome o;
            try
            {
                o = RunInstall(tc);
            }
            catch (const std::exception &e)
            {
                Fail(o, std::string("exception: ") + e.what());
            }
            if (record.is_open() && !o.record.is_null()) record << o.record.dump() << "\n";
            report(name, o);
        }
        std::cout << passed << " passed, " << failed << " failed\n";
        std::cout.flush();
        if (record.is_open()) record.close();
        // Detached completion threads of the library may still be unwinding; skip static
        // destructors.
        std::_Exit(failed == 0 ? 0 : 1);
    }
    catch (const std::exception &e)
    {
        std::cerr << "fomod-test: " << e.what() << "\n";
        return 2;
    }
}
