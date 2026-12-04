// fomod-abi-probe: drives edge cases of the ModInstaller.Native C ABI (argument validation,
// handler and dialog lifecycle, threading, presets as raw text, logging) against a library
// loaded at run time, so the C++ build can be checked against the .NET reference build's
// recorded output (tests/reference/abi-probes.txt).
//
//   fomod-abi-probe <library> list          -> prints probe names
//   fomod-abi-probe <library> <probe-name>  -> runs one probe, prints one line
//
// scripts/run-abi-probes.ps1 runs each probe in its own process, so a crash in one does not
// hide the others. Output: "<probe>: <result> alive=<delta>".
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#define __cdecl
#endif
#include "ModInstaller.Native.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace ModInstaller::Native;

namespace
{
    struct Lib
    {
        void *(__cdecl *common_alloc)(size_t);
        int32_t(__cdecl *alive)();
        void(__cdecl *dealloc)(param_ptr *);
        decltype(&ModInstaller::Native::create_handler) create_handler;
        decltype(&ModInstaller::Native::dispose_handler) dispose_handler;
        decltype(&ModInstaller::Native::install) install;
        decltype(&ModInstaller::Native::test_supported) test_supported;
        decltype(&ModInstaller::Native::set_file_system_callbacks) set_fs;
        decltype(&ModInstaller::Native::set_logging_callbacks) set_log;
        decltype(&ModInstaller::Native::log_message) log_message;
    } L;

    void *Sym(void *m, const char *n)
    {
#ifdef _WIN32
        return reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(m), n));
#else
        return dlsym(m, n);
#endif
    }

    std::string N(const char16_t *p, size_t max = 2000)
    {
        if (!p) return "<null>";
        std::string o;
        for (; *p && o.size() < max; ++p)
        {
            if (*p == '\n' || *p == '\r') { o += "\\n"; continue; }
            if (*p < 0x80) o.push_back(static_cast<char>(*p));
            else { char b[8]; std::snprintf(b, sizeof b, "\\u%04X", *p); o += b; }
        }
        return o;
    }

    char16_t *Copy(const std::u16string &s)
    {
        auto *p = static_cast<char16_t *>(L.common_alloc((s.size() + 1) * 2));
        std::memcpy(p, s.data(), s.size() * 2);
        p[s.size()] = 0;
        return p;
    }

    template <typename T, typename... A>
    T *Make(A... a)
    {
        void *mem = L.common_alloc(sizeof(T));
        return new (mem) T{a...};
    }

    // Consumes a returned struct: prints OK:<value> or ERR:<error>
    template <typename R>
    std::string Take(R *r)
    {
        if (!r) return "NULL-RESULT";
        std::string out;
        if (r->error) { out = "ERR:" + N(r->error); L.dealloc(r->error); }
        if constexpr (requires { r->value; })
        {
            if constexpr (std::is_same_v<std::remove_cv_t<std::remove_pointer_t<decltype(r->value)>>, char16_t>)
            {
                if (!r->error) out = "OK:" + N(r->value);
                if (r->value) L.dealloc(r->value);
            }
            else if (!r->error)
                out = "OK:ptr" + std::string(r->value ? "" : "(null)");
        }
        else if (!r->error)
            out = "OK";
        L.dealloc(r);
        return out;
    }

    // ---- host callbacks -------------------------------------------------------------------
    std::atomic<int> g_logs{0};
    std::u16string g_lastLog;
    param_int __cdecl Log(param_ptr *, param_int, param_string *m)
    {
        ++g_logs;
        g_lastLog = m ? std::u16string(m) : u"";
        return 0;
    }

    std::map<std::u16string, std::string> g_files; // name -> content
    return_value_data *__cdecl ReadFile(param_ptr *, param_string *p, param_int off, param_int len)
    {
        const auto it = g_files.find(p);
        if (it == g_files.end()) return Make<return_value_data>(nullptr, nullptr, 0);
        const std::string &d = it->second;
        int n = len == -1 ? static_cast<int>(d.size()) - off : std::min<int>(len, static_cast<int>(d.size()) - off);
        auto *buf = static_cast<uint8_t *>(L.common_alloc(n > 0 ? n : 1));
        if (n > 0) std::memcpy(buf, d.data() + off, n);
        return Make<return_value_data>(nullptr, buf, n);
    }
    return_value_json *__cdecl ReadDirFiles(param_ptr *, param_string *, param_string *, param_int) { return Make<return_value_json>(nullptr, Copy(u"[]")); }
    return_value_json *__cdecl ReadDirs(param_ptr *, param_string *) { return Make<return_value_json>(nullptr, Copy(u"[]")); }

    return_value_json *__cdecl GetAll(param_ptr *, param_bool) { return Make<return_value_json>(nullptr, Copy(u"[]")); }
    return_value_string *__cdecl AppVer(param_ptr *) { return Make<return_value_string>(nullptr, Copy(u"1.0.0")); }
    return_value_string *__cdecl GameVer(param_ptr *) { return Make<return_value_string>(nullptr, Copy(u"1.6.0")); }
    return_value_string *__cdecl ExtVer(param_ptr *, param_string *) { return Make<return_value_string>(nullptr, Copy(u"2.0")); }

    using SelFn = void(__cdecl *)(param_ptr *, param_int, param_int, param_json *, return_value_void *);
    using ContFn = void(__cdecl *)(param_ptr *, param_bool, param_int, return_value_void *);
    using CanFn = void(__cdecl *)(param_ptr *, return_value_void *);
    struct Dialog
    {
        param_ptr *ctx = nullptr;
        SelFn sel = nullptr;
        ContFn cont = nullptr;
        CanFn cancel = nullptr;
        int updates = 0;
        int lastStep = -99;
    } g_dlg;
    return_value_void *__cdecl StartDlg(param_ptr *, param_string *, param_json *, param_ptr *ctx, SelFn s, ContFn c, CanFn x)
    {
        g_dlg.ctx = ctx; g_dlg.sel = s; g_dlg.cont = c; g_dlg.cancel = x;
        return Make<return_value_void>(nullptr);
    }
    return_value_void *__cdecl EndDlg(param_ptr *) { return Make<return_value_void>(nullptr); }
    std::atomic<bool> g_crossThread{false};
    std::atomic<int> g_crossOk{0}, g_crossTimeout{0};
    return_value_void *__cdecl Update(param_ptr *, param_json *, param_int cur)
    {
        ++g_dlg.updates;
        g_dlg.lastStep = cur;
        if (g_crossThread.exchange(false))
        {
            // hand a selection to another thread and wait up to 2 s for it
            auto done = std::make_shared<std::atomic<bool>>(false);
            Dialog d = g_dlg;
            std::thread([d, done] {
                char16_t *ids = Copy(u"[0]");
                d.sel(d.ctx, 0, 0, ids, Make<return_value_void>(nullptr));
                *done = true;
            }).detach();
            for (int i = 0; i < 200 && !*done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (*done) ++g_crossOk; else ++g_crossTimeout;
        }
        return Make<return_value_void>(nullptr);
    }

    std::atomic<int> g_done{0};
    std::string g_result;
    void __cdecl Done(param_ptr *, return_value_json *r)
    {
        g_result = Take(r);
        ++g_done;
    }

    void *NewHandler()
    {
        return_value_ptr *h = L.create_handler(nullptr, &GetAll, &AppVer, &GameVer, &ExtVer, &StartDlg, &EndDlg, &Update);
        void *v = h->value;
        if (h->error) { std::printf("create_handler failed: %s\n", N(h->error).c_str()); std::exit(3); }
        L.dealloc(h);
        return v;
    }

    bool WaitDone(int n = 1, int ms = 5000)
    {
        for (int i = 0; i < ms / 10 && g_done < n; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return g_done >= n;
    }

    // The archive's file names use the platform's separator, as a host passes them.
#ifdef _WIN32
    const char16_t *kScriptName = u"fomod\\ModuleConfig.xml";
    const char16_t *kScriptFiles = u"[\"fomod\\\\ModuleConfig.xml\",\"a.esp\",\"b.esp\"]";
    const char16_t *kDirFiles = u"[\"a\\\\\",\"a\\\\b.esp\"]";
#else
    const char16_t *kScriptName = u"fomod/ModuleConfig.xml";
    const char16_t *kScriptFiles = u"[\"fomod/ModuleConfig.xml\",\"a.esp\",\"b.esp\"]";
    const char16_t *kDirFiles = u"[\"a/\",\"a/b.esp\"]";
#endif

    // a two-step FOMOD that opens a dialog
    const char *kTwoStep = R"(<?xml version="1.0" encoding="utf-8"?>
<config xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" xsi:noNamespaceSchemaLocation="http://qconsulting.ca/fo3/ModConfig5.0.xsd">
  <moduleName>Two</moduleName>
  <installSteps order="Explicit">
    <installStep name="one"><optionalFileGroups order="Explicit">
      <group name="g" type="SelectAny"><plugins order="Explicit">
        <plugin name="a"><description/><files><file source="a.esp"/></files><typeDescriptor><type name="Optional"/></typeDescriptor></plugin>
      </plugins></group></optionalFileGroups></installStep>
    <installStep name="two"><optionalFileGroups order="Explicit">
      <group name="g" type="SelectAny"><plugins order="Explicit">
        <plugin name="b"><description/><files><file source="b.esp"/></files><typeDescriptor><type name="Optional"/></typeDescriptor></plugin>
      </plugins></group></optionalFileGroups></installStep>
  </installSteps>
</config>)";

    // Installs a FOMOD given as text, with a raw (unparsed) preset string; returns
    // "<sync result> / callback <async result>".
    std::string InstallXml(const std::string &xml, const char16_t *preset)
    {
        void *h = NewHandler();
        g_files[kScriptName] = xml;
        L.set_fs(nullptr, &ReadFile, &ReadDirFiles, &ReadDirs);
        std::string r = Take(L.install(h, Copy(kScriptFiles), Copy(u"[]"), nullptr, Copy(u""),
                                       preset ? Copy(preset) : nullptr, 0, 1, nullptr, &Done));
        WaitDone(1, 1500);
        return r + " / callback " + (g_done ? g_result : "<none> dialogUpdates=" + std::to_string(g_dlg.updates));
    }

    std::string Replace(std::string s, const std::string &from, const std::string &to)
    {
        for (auto i = s.find(from); i != std::string::npos; i = s.find(from, i + to.size())) s.replace(i, from.size(), to);
        return s;
    }

    std::string InstallTwoStep(void *h)
    {
        g_files[kScriptName] = kTwoStep;
        L.set_fs(nullptr, &ReadFile, &ReadDirFiles, &ReadDirs);
        char16_t *files = Copy(kScriptFiles);
        char16_t *stops = Copy(u"[]");
        char16_t *script = Copy(u"");
        std::string r = Take(L.install(h, files, stops, nullptr, script, nullptr, 0, 1, nullptr, &Done));
        // the strings are read synchronously; keep them alive anyway until the end
        return r;
    }

    using Probe = std::function<std::string()>;
    std::vector<std::pair<std::string, Probe>> Probes()
    {
        std::vector<std::pair<std::string, Probe>> p;
        const auto ts = [](const char16_t *files, const char16_t *allowed) {
            char16_t *f = files ? Copy(files) : nullptr;
            char16_t *a = allowed ? Copy(allowed) : nullptr;
            std::string r = Take(L.test_supported(f, a));
            if (f) L.dealloc(f);
            if (a) L.dealloc(a);
            return r;
        };
        p.push_back({"ts_null_files", [=] { return ts(nullptr, u"[\"XmlScript\"]"); }});
        p.push_back({"ts_json_null_files", [=] { return ts(u"null", u"[\"XmlScript\"]"); }});
        p.push_back({"ts_null_allowed_noscript", [=] { return ts(u"[\"a.esp\"]", nullptr); }});
        p.push_back({"ts_null_allowed_script", [=] { return ts(u"[\"fomod/ModuleConfig.xml\"]", nullptr); }});
        p.push_back({"ts_empty_files_null_allowed", [=] { return ts(u"[]", nullptr); }});
        p.push_back({"ts_bad_json", [=] { return ts(u"[", u"[]"); }});
        p.push_back({"ts_number_elem", [=] { return ts(u"[\"a\",1]", u"[\"Basic\"]"); }});
        p.push_back({"ts_null_elem", [=] { return ts(u"[null,\"fomod/ModuleConfig.xml\"]", u"[\"XmlScript\"]"); }});
        p.push_back({"ts_object", [=] { return ts(u"{}", u"[]"); }});
        p.push_back({"ts_lone_surrogate_raw", [=] {
                         std::u16string f = u"[\"x";
                         f.push_back(0xD800);
                         f += u".esp\"]";
                         return ts(f.c_str(), u"[\"Basic\"]");
                     }});
        p.push_back({"ts_lone_surrogate_escaped", [=] { return ts(u"[\"x\\uD800.esp\"]", u"[\"Basic\"]"); }});
        p.push_back({"ts_trailing_comma", [=] { return ts(u"[\"a.esp\",]", u"[\"Basic\"]"); }});
        p.push_back({"ts_comment", [=] { return ts(u"[\"a.esp\" /*c*/]", u"[\"Basic\"]"); }});
        p.push_back({"ts_bom_prefixed", [=] { return ts(u"﻿[\"a.esp\"]", u"[\"Basic\"]"); }});
        p.push_back({"ts_nul_in_string", [=] { return ts(u"[\"a\\u0000b.esp\"]", u"[\"Basic\"]"); }});
        p.push_back({"ts_deep_nesting", [=] {
                         std::u16string f(5000, u'['); f += std::u16string(5000, u']');
                         return ts(f.c_str(), u"[\"Basic\"]");
                     }});
        p.push_back({"ts_dup_script_dirs", [=] { return ts(u"[\"b/fomod/ModuleConfig.xml\",\"a/fomod/ModuleConfig.xml\"]", u"[\"XmlScript\"]"); }});

        // install: argument validation
        const auto inst = [](bool handle, const char16_t *files, const char16_t *stops, const char16_t *script, const char16_t *preset) {
            void *h = handle ? NewHandler() : nullptr;
            L.set_fs(nullptr, &ReadFile, &ReadDirFiles, &ReadDirs);
            char16_t *f = files ? Copy(files) : nullptr;
            char16_t *s = stops ? Copy(stops) : nullptr;
            char16_t *sc = script ? Copy(script) : nullptr;
            char16_t *pr = preset ? Copy(preset) : nullptr;
            std::string r = Take(L.install(h, f, s, nullptr, sc, pr, 0, 1, nullptr, &Done));
            if (r == "OK")
            {
                WaitDone();
                r += " / callback " + g_result;
            }
            return r;
        };
        p.push_back({"inst_null_handle", [=] { return inst(false, u"[]", u"[]", u"", nullptr); }});
        p.push_back({"inst_null_files", [=] { return inst(true, nullptr, u"[]", u"", nullptr); }});
        p.push_back({"inst_json_null_files", [=] { return inst(true, u"null", u"[]", u"", nullptr); }});
        p.push_back({"inst_null_stops", [=] { return inst(true, u"[\"a.esp\"]", nullptr, u"", nullptr); }});
        p.push_back({"inst_null_script_path", [=] { return inst(true, u"[\"a.esp\"]", u"[]", nullptr, nullptr); }});
        p.push_back({"inst_preset_json_null", [=] { return inst(true, u"[\"a.esp\"]", u"[]", u"", u"null"); }});
        p.push_back({"inst_preset_bad_json", [=] { return inst(true, u"[\"a.esp\"]", u"[]", u"", u"{"); }});
        p.push_back({"inst_preset_object_basic", [=] { return inst(true, u"[\"a.esp\"]", u"[]", u"", u"{}"); }});
        p.push_back({"inst_bad_stop_regex", [=] { return inst(true, u"[\"a.esp\"]", u"[\"(\"]", u"", nullptr); }});
        p.push_back({"inst_null_elem", [=] { return inst(true, u"[null,\"a.esp\"]", u"[]", u"", nullptr); }});
        p.push_back({"inst_dir_only", [=] { return inst(true, kDirFiles, u"[]", u"", nullptr); }});

        // handlers
        p.push_back({"create_handler_all_null", [] {
                         return Take(L.create_handler(nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr));
                     }});
        p.push_back({"dispose_null", [] { return Take(L.dispose_handler(nullptr)); }});
        p.push_back({"dispose_twice", [] {
                         void *h = NewHandler();
                         std::string a = Take(L.dispose_handler(h));
                         std::string b = Take(L.dispose_handler(h));
                         return a + " / " + b;
                     }});

        // dialog lifecycle
        p.push_back({"dialog_dispose_then_continue", [] {
                         void *h = NewHandler();
                         std::string r = InstallTwoStep(h);
                         std::string d = Take(L.dispose_handler(h));
                         if (!g_dlg.cont) return r + " no dialog";
                         g_dlg.cont(g_dlg.ctx, 1, g_dlg.lastStep, Make<return_value_void>(nullptr));
                         g_dlg.cont(g_dlg.ctx, 1, g_dlg.lastStep, Make<return_value_void>(nullptr));
                         WaitDone();
                         return r + " dispose=" + d + " updates=" + std::to_string(g_dlg.updates) + " result=" + g_result;
                     }});
        p.push_back({"dialog_second_install_same_handler", [] {
                         void *h = NewHandler();
                         InstallTwoStep(h);
                         g_dlg.cont(g_dlg.ctx, 1, g_dlg.lastStep, Make<return_value_void>(nullptr));
                         g_dlg.cont(g_dlg.ctx, 1, g_dlg.lastStep, Make<return_value_void>(nullptr));
                         WaitDone(1);
                         std::string first = g_result;
                         g_dlg = Dialog{};
                         std::string r = InstallTwoStep(h);
                         WaitDone(2, 2000);
                         return "first=" + first + " second=" + r + " updates=" + std::to_string(g_dlg.updates) +
                                " done=" + std::to_string(g_done.load()) + " result=" + g_result;
                     }});
        p.push_back({"dialog_stale_continue_after_done", [] {
                         void *h = NewHandler();
                         InstallTwoStep(h);
                         auto old = g_dlg;
                         g_dlg.cont(g_dlg.ctx, 1, g_dlg.lastStep, Make<return_value_void>(nullptr));
                         g_dlg.cont(g_dlg.ctx, 1, g_dlg.lastStep, Make<return_value_void>(nullptr));
                         WaitDone(1);
                         // the install is over: poke the dialog again
                         old.cont(old.ctx, 0, -1, Make<return_value_void>(nullptr));
                         old.sel(old.ctx, 0, 0, Copy(u"[0]"), Make<return_value_void>(nullptr));
                         std::this_thread::sleep_for(std::chrono::milliseconds(300));
                         return "done=" + std::to_string(g_done.load()) + " updates=" + std::to_string(g_dlg.updates) + " result=" + g_result;
                     }});
        p.push_back({"dialog_select_bad_json", [] {
                         void *h = NewHandler();
                         InstallTwoStep(h);
                         char16_t *ids = Copy(u"[1e3]");
                         g_dlg.sel(g_dlg.ctx, 0, 0, ids, Make<return_value_void>(nullptr));
                         std::this_thread::sleep_for(std::chrono::milliseconds(300));
                         return "done=" + std::to_string(g_done.load()) + " updates=" + std::to_string(g_dlg.updates) + " result=" + g_result;
                     }});
        p.push_back({"dialog_select_null_json", [] {
                         void *h = NewHandler();
                         InstallTwoStep(h);
                         g_dlg.sel(g_dlg.ctx, 0, 0, nullptr, Make<return_value_void>(nullptr));
                         std::this_thread::sleep_for(std::chrono::milliseconds(300));
                         return "done=" + std::to_string(g_done.load()) + " updates=" + std::to_string(g_dlg.updates) + " result=" + g_result;
                     }});
        p.push_back({"dialog_select_huge_option_id", [] {
                         void *h = NewHandler();
                         InstallTwoStep(h);
                         g_dlg.sel(g_dlg.ctx, 0, 0, Copy(u"[2147483647,-1,0]"), Make<return_value_void>(nullptr));
                         std::this_thread::sleep_for(std::chrono::milliseconds(300));
                         return "done=" + std::to_string(g_done.load()) + " updates=" + std::to_string(g_dlg.updates) + " result=" + g_result;
                     }});
        p.push_back({"dialog_cancel_twice", [] {
                         void *h = NewHandler();
                         InstallTwoStep(h);
                         g_dlg.cancel(g_dlg.ctx, Make<return_value_void>(nullptr));
                         WaitDone(1);
                         g_dlg.cancel(g_dlg.ctx, Make<return_value_void>(nullptr));
                         std::this_thread::sleep_for(std::chrono::milliseconds(300));
                         return "done=" + std::to_string(g_done.load()) + " result=" + g_result;
                     }});

        // A host whose UpdateState hands work to another thread and waits for it (e.g. a UI
        // thread marshal). The other thread calls back into the dialog.
        p.push_back({"update_state_waits_for_other_thread", [] {
                         g_crossThread = true;
                         void *h = NewHandler();
                         InstallTwoStep(h);
                         return "crossThreadSelectCompleted=" + std::to_string(g_crossOk.load()) + " timedOut=" + std::to_string(g_crossTimeout.load()) +
                                " updates=" + std::to_string(g_dlg.updates);
                     }});
        p.push_back({"null_ui_callbacks_install", [] {
                         return_value_ptr *hr = L.create_handler(nullptr, &GetAll, &AppVer, &GameVer, &ExtVer, nullptr, nullptr, nullptr);
                         if (hr->error) return Take(hr);
                         void *h = hr->value;
                         L.dealloc(hr);
                         std::string r = InstallTwoStep(h);
                         WaitDone(1, 1000);
                         return "install=" + r + " done=" + std::to_string(g_done.load()) + " result=" + g_result;
                     }});
        p.push_back({"inst_lone_surrogate_name", [] {
                         void *h = NewHandler();
                         L.set_fs(nullptr, &ReadFile, &ReadDirFiles, &ReadDirs);
                         std::u16string f = u"[\"x";
                         f.push_back(0xD800);
                         f += u".esp\"]";
                         std::string r = Take(L.install(h, Copy(f), Copy(u"[]"), nullptr, Copy(u""), nullptr, 0, 1, nullptr, &Done));
                         WaitDone();
                         return r + " / callback " + g_result;
                     }});

        // stop-pattern regex semantics (.NET Regex vs PCRE2), via BasicModInstall's prefix
        p.push_back({"regex_w_superscript", [=] { return inst(true, u"[\"a/b²c.esp\"]", u"[\"(^|/)\\\\w+\\\\.esp$\"]", u"", nullptr); }});
        p.push_back({"regex_long_s", [=] { return inst(true, u"[\"x/ſkse/a.dll\"]", u"[\"(^|/)skse(/|$)\"]", u"", nullptr); }});
        p.push_back({"regex_class_subtraction", [=] { return inst(true, u"[\"x/zata/a.esp\"]", u"[\"[a-z-[d]]ata/\"]", u"", nullptr); }});
        p.push_back({"regex_long_path_jit_stack", [=] {
                         std::u16string f = u"[\"";
                         for (int i = 0; i < 4000; ++i) f += u"ab/";
                         f += u"x.esp\"]";
                         return inst(true, f.c_str(), u"[\"(?:(.))*?/x\\\\.esp$\"]", u"", nullptr).substr(0, 140);
                     }});

        // presets passed as raw text (fomod-test re-serialises presets, which hides these)
        p.push_back({"preset_text_null_fomod", [] { return InstallXml(kTwoStep, u"null"); }});
        p.push_back({"preset_number_name", [] {
                         return InstallXml(Replace(kTwoStep, "name=\"two\"", "name=\"1E-05\""),
                                           u"[{\"name\":0.00001,\"groups\":[{\"name\":\"g\",\"choices\":[{\"name\":\"b\",\"idx\":0}]}]}]");
                     }});
        p.push_back({"preset_number_name_1e15", [] {
                         return InstallXml(Replace(kTwoStep, "name=\"two\"", "name=\"1000000000000000\""),
                                           u"[{\"name\":1e15,\"groups\":[{\"name\":\"g\",\"choices\":[{\"name\":\"b\",\"idx\":0}]}]}]");
                     }});
        p.push_back({"preset_case_duplicate_keys", [] {
                         return InstallXml(kTwoStep, u"[{\"name\":\"one\",\"Name\":\"two\",\"groups\":[{\"name\":\"g\",\"choices\":[{\"name\":\"b\",\"idx\":0}]}]}]");
                     }});
        p.push_back({"regex_possessive_quantifier", [=] { return inst(true, u"[\"aa/x.esp\"]", u"[\"a++/\"]", u"", nullptr); }});

        // More .NET Regex semantics, through FindPathPrefix (RegexOptions.IgnoreCase): the stop
        // pattern "(^|/)<pattern>(/|$)" against "q/<dir>/b.esp". A match strips "q/".
        const auto json = [](std::u16string_view s) {
            std::u16string o = u"\"";
            for (char16_t c : s)
            {
                if (c < 0x20)
                {
                    const char16_t hex[] = u"0123456789ABCDEF";
                    o += u"\\u00";
                    o.push_back(hex[c >> 4]);
                    o.push_back(hex[c & 15]);
                    continue;
                }
                if (c == u'\\' || c == u'"') o.push_back(u'\\');
                o.push_back(c);
            }
            return o + u"\"";
        };
        const auto stop = [=](std::u16string pattern, std::u16string dir) {
            const std::u16string files = u"[" + json(u"q/" + dir + u"/b.esp") + u"]";
            const std::u16string stops = u"[" + json(u"(^|/)" + pattern + u"(/|$)") + u"]";
            return inst(true, files.c_str(), stops.c_str(), u"", nullptr);
        };
        const std::pair<const char *, std::pair<std::u16string, std::u16string>> regexCases[] = {
            {"regex_ic_kelvin", {u"kk", u"Kk"}},
            {"regex_ic_ohm", {u"ω", u"Ω"}},
            {"regex_ic_micro", {u"μ", u"µ"}},
            {"regex_ic_final_sigma", {u"σ", u"ς"}},
            {"regex_ic_capital_sharp_s", {u"ß", u"ẞ"}},
            {"regex_ic_dotted_i", {u"i", u"İ"}},
            {"regex_ic_titlecase", {u"ǆ", u"ǅ"}},
            {"regex_ic_range_kelvin", {u"[a-z]+", u"KELVINK"}},
            {"regex_ic_negated_kelvin", {u"[^k]", u"K"}},
            {"regex_ic_category_lu", {uR"(\p{Lu}+)", u"abc"}},
            {"regex_ic_negated_category", {uR"(\P{Ll}+)", u"ABC"}},
            {"regex_word_superscript_boundary", {uR"(x\b)", u"x²"}},
            {"regex_subtraction_word", {uR"([\w-[a-z]]+)", u"ABC"}},
            {"regex_subtraction_category", {uR"([\p{L}-[\p{Lu}]]+)", u"abc"}},
            {"regex_block_greek", {uR"(\p{IsGreek}+)", u"αβγ"}},
            {"regex_block_basic_latin", {uR"(\p{IsBasicLatin}+)", u"abc"}},
            {"regex_unknown_property", {uR"(\p{Greek}+)", u"α"}},
            {"regex_brace_literal", {u"a{,2}", u"a{,2}"}},
            {"regex_escape_u", {uR"(A)", u"A"}},
            {"regex_escape_x_braces", {uR"(\x{41})", u"A"}},
            {"regex_escape_underscore", {uR"(\_x)", u"_x"}},
            {"regex_escape_quote", {uR"(\Qa\E)", u"a"}},
            {"regex_escape_h", {uR"(\h)", u"x"}},
            {"regex_escape_v", {uR"(a\v?)", u"a"}},
            {"regex_lazy_quantifier", {u"a+?b", u"aab"}},
            {"regex_nested_brace_quantifier", {u"a{2}+", u"aaaa"}},
            {"regex_nested_lazy", {u"a+??", u"a"}},
            {"regex_inline_case", {u"(?-i)K", u"k"}},
            {"regex_inline_case_group", {u"(?-i:K)(?i:x)", u"KX"}},
            {"regex_extended_mode", {u"(?x) a b # comment", u"ab"}},
            {"regex_named_backreference", {uR"((?<n>a)\k<n>)", u"aa"}},
            {"regex_space_nbsp", {uR"(\s+)", u"  "}},
            {"regex_digit_arabic", {uR"(\d)", u"٣"}},
            {"regex_dot_newline", {u"a.b", u"a\nb"}},
        };
        for (const auto &[name, c] : regexCases)
        {
            const auto pattern = c.first, dir = c.second;
            p.push_back({name, [=] { return stop(pattern, dir); }});
        }

        // logging
        p.push_back({"log_message_null", [] {
                         L.set_log(nullptr, &Log);
                         L.log_message(2, nullptr);
                         return "logs=" + std::to_string(g_logs.load()) + " last=" + N(g_lastLog.c_str());
                     }});
        p.push_back({"dealloc_untracked", [] {
                         static char buf[16];
                         L.set_log(nullptr, &Log);
                         L.dealloc(buf);
                         return "survived logs=" + std::to_string(g_logs.load());
                     }});
        p.push_back({"alloc_zero", [] {
                         void *a = L.common_alloc(0);
                         const int n = L.alive();
                         L.dealloc(a);
                         return std::string(a ? "ptr" : "null") + " aliveWhileHeld=" + std::to_string(n);
                     }});
        return p;
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) { std::fprintf(stderr, "usage: abi_probe <lib> list|<probe>\n"); return 2; }
#ifdef _WIN32
    void *m = LoadLibraryA(argv[1]);
#else
    void *m = dlopen(argv[1], RTLD_NOW);
#endif
    if (!m) { std::fprintf(stderr, "cannot load %s\n", argv[1]); return 2; }
    L.common_alloc = reinterpret_cast<decltype(L.common_alloc)>(Sym(m, "common_alloc"));
    L.alive = reinterpret_cast<decltype(L.alive)>(Sym(m, "common_alloc_alive_count"));
    L.dealloc = reinterpret_cast<decltype(L.dealloc)>(Sym(m, "common_dealloc"));
    L.create_handler = reinterpret_cast<decltype(L.create_handler)>(Sym(m, "create_handler"));
    L.dispose_handler = reinterpret_cast<decltype(L.dispose_handler)>(Sym(m, "dispose_handler"));
    L.install = reinterpret_cast<decltype(L.install)>(Sym(m, "install"));
    L.test_supported = reinterpret_cast<decltype(L.test_supported)>(Sym(m, "test_supported"));
    L.set_fs = reinterpret_cast<decltype(L.set_fs)>(Sym(m, "set_file_system_callbacks"));
    L.set_log = reinterpret_cast<decltype(L.set_log)>(Sym(m, "set_logging_callbacks"));
    L.log_message = reinterpret_cast<decltype(L.log_message)>(Sym(m, "log_message"));

    const auto probes = Probes();
    const std::string which = argv[2];
    if (which == "list")
    {
        for (const auto &[n, f] : probes) std::printf("%s\n", n.c_str());
        return 0;
    }
    for (const auto &[n, f] : probes)
        if (n == which)
        {
            const int before = L.alive();
            std::string r = f();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            std::printf("%s: %s alive=%+d\n", n.c_str(), r.c_str(), L.alive() - before);
            std::fflush(stdout);
            std::_Exit(0);
        }
    std::fprintf(stderr, "no probe %s\n", which.c_str());
    return 2;
}
