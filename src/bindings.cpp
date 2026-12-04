// The C ABI of ModInstaller.Native (see include/ModInstaller.Native.h), reimplemented.
//
// Memory contract (from BUTR.NativeAOT.Shared, which the original uses):
//  - every struct/string/buffer crossing the boundary is allocated with common_alloc and
//    released with common_dealloc; common_alloc_alive_count reports live allocations;
//  - values this library returns are owned by the caller;
//  - values a host callback returns to this library are owned (and freed) by the library;
//  - strings this library passes *into* a callback are only valid during the call.
#include "bindings_internal.hpp"

#include "installer.hpp"
#include "logger.hpp"
#include "validator.hpp"
#include "FomodValidator.h"

#define FOMOD_EXPORT_ADDITION

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_set>

using namespace ModInstaller::Native;

namespace fomod::abi
{
    // ---- allocator ----------------------------------------------------------------------
    namespace
    {
        std::mutex g_allocMutex;
        std::unordered_set<void *> &Live()
        {
            static auto *set = new std::unordered_set<void *>(); // intentionally leaked
            return *set;
        }
    }

    void *Alloc(std::size_t size)
    {
        void *p = std::malloc(size == 0 ? 1 : size);
        if (!p) throw std::bad_alloc();
        std::lock_guard lock(g_allocMutex);
        Live().insert(p);
        return p;
    }

    void Free(void *p)
    {
        if (!p) return;
        {
            std::lock_guard lock(g_allocMutex);
            if (Live().erase(p) == 0)
            {
                // The original throws AllocationException("Deallocating an untracked pointer!")
                // and leaves the memory alone.
                logger::Log(logger::Level::Error, u"common_dealloc", u"Deallocation: Deallocating an untracked pointer!");
                return;
            }
        }
        std::free(p);
    }

    int AliveCount()
    {
        std::lock_guard lock(g_allocMutex);
        return static_cast<int>(Live().size());
    }

    char16_t *CopyString(uview s)
    {
        auto *dst = static_cast<char16_t *>(Alloc((s.size() + 1) * sizeof(char16_t)));
        std::memcpy(dst, s.data(), s.size() * sizeof(char16_t));
        dst[s.size()] = 0;
        return dst;
    }

    char16_t *CopyString(const nstr &s)
    {
        return s ? CopyString(uview(*s)) : nullptr;
    }

    ustr ReadString(const char16_t *p)
    {
        if (!p) return ustr();
        return ustr(p);
    }

    template <typename T, typename... Args>
    T *Create(Args &&...args)
    {
        void *mem = Alloc(sizeof(T));
        return new (mem) T{std::forward<Args>(args)...};
    }

    return_value_void *VoidValue() { return Create<return_value_void>(nullptr); }
    return_value_void *VoidError(uview e) { return Create<return_value_void>(CopyString(e)); }
    return_value_json *JsonValue(const nstr &v) { return Create<return_value_json>(nullptr, CopyString(v)); }
    return_value_json *JsonError(uview e) { return Create<return_value_json>(CopyString(e), nullptr); }
    return_value_ptr *PtrValue(void *v) { return Create<return_value_ptr>(nullptr, v); }
    return_value_ptr *PtrError(uview e) { return Create<return_value_ptr>(CopyString(e), nullptr); }
    return_value_async *AsyncValue() { return Create<return_value_async>(nullptr); }
    return_value_async *AsyncError(uview e) { return Create<return_value_async>(CopyString(e)); }

    // ---- consuming owned values returned by host callbacks -------------------------------
    [[noreturn]] void ThrowNativeCall(char16_t *error)
    {
        ustr message = ReadString(error);
        Free(error);
        Throw("BUTR.NativeAOT.Shared.NativeCallException", message);
    }

    void TakeVoid(return_value_void *r)
    {
        if (!r) ThrowNullReference();
        char16_t *error = r->error;
        Free(r);
        if (error) ThrowNativeCall(error);
    }

    ustr TakeString(return_value_string *r)
    {
        if (!r) ThrowNullReference();
        char16_t *error = r->error, *value = r->value;
        Free(r);
        if (error)
        {
            Free(value);
            ThrowNativeCall(error);
        }
        ustr out = ReadString(value);
        Free(value);
        return out;
    }

    std::optional<ustr> TakeJson(return_value_json *r)
    {
        if (!r) ThrowNullReference();
        char16_t *error = r->error, *value = r->value;
        Free(r);
        if (error)
        {
            Free(value);
            ThrowNativeCall(error);
        }
        if (!value) return std::nullopt;
        ustr out = ReadString(value);
        Free(value);
        return out;
    }

    std::vector<std::uint8_t> TakeData(return_value_data *r)
    {
        if (!r) ThrowNullReference();
        char16_t *error = r->error;
        std::uint8_t *value = r->value;
        const int length = r->length;
        Free(r);
        if (error)
        {
            Free(value);
            ThrowNativeCall(error);
        }
        std::vector<std::uint8_t> out;
        if (value && length > 0) out.assign(value, value + length);
        Free(value);
        return out;
    }
}

namespace fomod
{
    using namespace abi;

    namespace
    {
        using FnPluginsGetAll = return_value_json *(__cdecl *)(param_ptr *, param_bool);
        using FnGetString = return_value_string *(__cdecl *)(param_ptr *);
        using FnGetExtender = return_value_string *(__cdecl *)(param_ptr *, param_string *);
        using FnSelectCb = void(__cdecl *)(param_ptr *, param_int, param_int, param_json *, return_value_void *);
        using FnContCb = void(__cdecl *)(param_ptr *, param_bool, param_int, return_value_void *);
        using FnCancelCb = void(__cdecl *)(param_ptr *, return_value_void *);
        using FnStartDialog = return_value_void *(__cdecl *)(param_ptr *, param_string *, param_json *, param_ptr *, FnSelectCb,
                                                             FnContCb, FnCancelCb);
        using FnEndDialog = return_value_void *(__cdecl *)(param_ptr *);
        using FnUpdateState = return_value_void *(__cdecl *)(param_ptr *, param_json *, param_int);
        using FnReadFile = return_value_data *(__cdecl *)(param_ptr *, param_string *, param_int, param_int);
        using FnReadDirFiles = return_value_json *(__cdecl *)(param_ptr *, param_string *, param_string *, param_int);
        using FnReadDirs = return_value_json *(__cdecl *)(param_ptr *, param_string *);
        using FnLog = param_int(__cdecl *)(param_ptr *, param_int, param_string *);
        using FnInstallCallback = void(__cdecl *)(param_ptr *, return_value_json *);

        // ---- dialog callback registry (replaces the original's GCHandle) ---------------------
        struct DialogCallbacks
        {
            SelectFn select;
            ContinueFn cont;
            CancelFn cancel;
        };

        std::mutex g_dialogMutex;
        std::map<std::uintptr_t, std::shared_ptr<DialogCallbacks>> g_dialogs;
        std::atomic<std::uintptr_t> g_nextId{0x1000};

        std::shared_ptr<DialogCallbacks> FindDialog(param_ptr *owner)
        {
            std::lock_guard lock(g_dialogMutex);
            const auto it = g_dialogs.find(reinterpret_cast<std::uintptr_t>(owner));
            return it == g_dialogs.end() ? nullptr : it->second;
        }

        // Consumes the owned result the host passes alongside a dialog callback.
        bool AcceptCallbackResult(const char16_t *what, return_value_void *pResult)
        {
            try
            {
                TakeVoid(pResult);
                return true;
            }
            catch (const std::exception &e)
            {
                logger::Log(logger::Level::Error, what, DescribeException(e));
                return false;
            }
        }

        void __cdecl StartDialogSelectCallback(param_ptr *owner, param_int stepId, param_int groupId, param_json *optionIds,
                                               return_value_void *pResult)
        {
            const auto dialog = FindDialog(owner);
            if (!dialog)
            {
                logger::Log(logger::Level::Error, u"StartDialogSelectCallback", u"Invalid GCHandle.");
                return;
            }
            if (!AcceptCallbackResult(u"StartDialogSelectCallback", pResult)) return;
            try
            {
                const auto ids = ParseIntArray(ReadString(optionIds), "StartDialogSelectCallback");
                if (!ids) Throw("System.ArgumentNullException", u"Value cannot be null. (Parameter 'collection')");
                dialog->select(stepId, groupId, *ids);
            }
            catch (const std::exception &e)
            {
                logger::Log(logger::Level::Error, u"StartDialogSelectCallback", DescribeException(e));
            }
        }

        void __cdecl StartDialogContinueCallback(param_ptr *owner, param_bool forward, param_int currentStepId, return_value_void *pResult)
        {
            const auto dialog = FindDialog(owner);
            if (!dialog)
            {
                logger::Log(logger::Level::Error, u"StartDialogContinueCallback", u"Invalid GCHandle.");
                return;
            }
            if (!AcceptCallbackResult(u"StartDialogContinueCallback", pResult)) return;
            try
            {
                dialog->cont(forward == 1, currentStepId);
            }
            catch (const std::exception &e)
            {
                logger::Log(logger::Level::Error, u"StartDialogContinueCallback", DescribeException(e));
            }
        }

        void __cdecl StartDialogCancelCallback(param_ptr *owner, return_value_void *pResult)
        {
            const auto dialog = FindDialog(owner);
            if (!dialog)
            {
                logger::Log(logger::Level::Error, u"StartDialogCancelCallback", u"Invalid GCHandle.");
                return;
            }
            if (!AcceptCallbackResult(u"StartDialogCancelCallback", pResult)) return;
            try
            {
                dialog->cancel();
            }
            catch (const std::exception &e)
            {
                logger::Log(logger::Level::Error, u"StartDialogCancelCallback", DescribeException(e));
            }
        }

        // ---- the handler (NativeCoreDelegatesHandler) ----------------------------------------
        class NativeHandler final : public CoreDelegates, PluginDelegates, ContextDelegates, UIDelegates
        {
        public:
            NativeHandler(param_ptr *owner, FnPluginsGetAll getAll, FnGetString appVersion, FnGetString gameVersion,
                          FnGetExtender extenderVersion, FnStartDialog startDialog, FnEndDialog endDialog, FnUpdateState updateState)
                : m_owner(owner), m_getAll(getAll), m_appVersion(appVersion), m_gameVersion(gameVersion),
                  m_extenderVersion(extenderVersion), m_startDialog(startDialog), m_endDialog(endDialog), m_updateState(updateState)
            {
            }

            ~NativeHandler() override
            {
                std::lock_guard lock(g_dialogMutex);
                for (auto id : m_dialogIds) g_dialogs.erase(id);
            }

            PluginDelegates &plugin() override { return *this; }
            ContextDelegates &context() override { return *this; }
            UIDelegates &ui() override { return *this; }

            // PluginDelegates
            std::vector<ustr> GetAll(bool activeOnly) override
            {
                logger::Scope log(u"GetAll");
                try
                {
                    auto json = TakeJson(m_getAll(m_owner, activeOnly ? 1 : 0));
                    if (!json) return {};
                    auto list = ParseStringArray(*json, "GetAll");
                    return list ? std::move(*list) : std::vector<ustr>{};
                }
                catch (const std::exception &e)
                {
                    log.Exception(e);
                    throw;
                }
            }

            bool IsActive(uview name) override
            {
                std::lock_guard lock(m_cacheMutex);
                if (!m_activeCache) m_activeCache = GetAll(true);
                return Find(*m_activeCache, name);
            }

            bool IsPresent(uview name) override
            {
                std::lock_guard lock(m_cacheMutex);
                if (!m_presentCache) m_presentCache = GetAll(false);
                return Find(*m_presentCache, name);
            }

            // ContextDelegates
            ustr GetAppVersion() override { return CallString(u"GetAppVersion", [&] { return m_appVersion(m_owner); }); }
            ustr GetCurrentGameVersion() override
            {
                return CallString(u"GetCurrentGameVersion", [&] { return m_gameVersion(m_owner); });
            }
            ustr GetExtenderVersion(uview extender) override
            {
                ustr copy(extender);
                return CallString(u"GetExtenderVersion", [&] { return m_extenderVersion(m_owner, copy.data()); });
            }

            // UIDelegates
            void StartDialog(const ustr &moduleName, const HeaderImage &image, SelectFn select, ContinueFn cont, CancelFn cancel) override
            {
                logger::Scope log(u"StartDialog");
                if (m_currentDialog != 0)
                    Throw("System.Exception", u"Should be null");
                const std::uintptr_t id = g_nextId.fetch_add(16);
                {
                    std::lock_guard lock(g_dialogMutex);
                    g_dialogs[id] = std::make_shared<DialogCallbacks>(DialogCallbacks{std::move(select), std::move(cont), std::move(cancel)});
                }
                m_currentDialog = id;
                m_dialogIds.push_back(id);
                ustr name = moduleName;
                ustr imageJson = SerializeHeaderImage(image);
                try
                {
                    TakeVoid(m_startDialog(m_owner, name.data(), imageJson.data(), reinterpret_cast<param_ptr *>(id),
                                           &StartDialogSelectCallback, &StartDialogContinueCallback, &StartDialogCancelCallback));
                }
                catch (const std::exception &e)
                {
                    log.Exception(e);
                    std::lock_guard lock(g_dialogMutex);
                    g_dialogs.erase(id);
                    m_currentDialog = 0;
                }
            }

            void EndDialog() override
            {
                logger::Scope log(u"EndDialog");
                try
                {
                    TakeVoid(m_endDialog(m_owner));
                }
                catch (const std::exception &e)
                {
                    log.Exception(e);
                }
            }

            void UpdateState(const std::vector<UiStep> &installSteps, int currentStep) override
            {
                logger::Scope log(u"UpdateState");
                ustr json = SerializeInstallerSteps(installSteps);
                try
                {
                    TakeVoid(m_updateState(m_owner, json.data(), currentStep));
                }
                catch (const std::exception &e)
                {
                    log.Exception(e);
                }
            }

        private:
            template <typename F>
            ustr CallString(const char16_t *what, F &&call)
            {
                logger::Scope log(what);
                try
                {
                    return TakeString(call());
                }
                catch (const std::exception &e)
                {
                    log.Exception(e);
                    throw;
                }
            }

            static bool Find(const std::vector<ustr> &list, uview name)
            {
                for (const auto &p : list)
                    if (EqualsIgnoreCase(p, name)) return true;
                return false;
            }

            param_ptr *m_owner;
            FnPluginsGetAll m_getAll;
            FnGetString m_appVersion;
            FnGetString m_gameVersion;
            FnGetExtender m_extenderVersion;
            FnStartDialog m_startDialog;
            FnEndDialog m_endDialog;
            FnUpdateState m_updateState;

            std::mutex m_cacheMutex;
            std::optional<std::vector<ustr>> m_activeCache;
            std::optional<std::vector<ustr>> m_presentCache;
            std::uintptr_t m_currentDialog = 0;
            std::vector<std::uintptr_t> m_dialogIds;
        };

        std::mutex g_handlerMutex;
        std::map<std::uintptr_t, std::shared_ptr<NativeHandler>> g_handlers;

        std::shared_ptr<NativeHandler> FindHandler(param_ptr *p)
        {
            std::lock_guard lock(g_handlerMutex);
            const auto it = g_handlers.find(reinterpret_cast<std::uintptr_t>(p));
            return it == g_handlers.end() ? nullptr : it->second;
        }

        // ---- file system callbacks ------------------------------------------------------------
        class CallbackFileSystem final : public IFileSystem
        {
        public:
            CallbackFileSystem(param_ptr *owner, FnReadFile readFile, FnReadDirFiles readDirFiles, FnReadDirs readDirs)
                : m_owner(owner), m_readFile(readFile), m_readDirFiles(readDirFiles), m_readDirs(readDirs)
            {
            }

            std::optional<std::vector<std::uint8_t>> ReadFileContent(uview filePath, int offset, int length) override
            {
                logger::Scope log(u"ReadFileContent");
                ustr copy(filePath);
                try
                {
                    return TakeData(m_readFile(m_owner, copy.data(), offset, length));
                }
                catch (const std::exception &e)
                {
                    log.Exception(e);
                    return std::nullopt;
                }
            }

        private:
            param_ptr *m_owner;
            FnReadFile m_readFile;
            FnReadDirFiles m_readDirFiles;
            FnReadDirs m_readDirs;
        };

        template <typename F>
        auto Guard(const char16_t *what, F &&body) -> decltype(body())
        {
            logger::Scope log(what);
            try
            {
                return body();
            }
            catch (const std::exception &e)
            {
                log.Exception(e);
                throw;
            }
        }
    }
}

// =========================================================================================
// exported functions
// =========================================================================================
using namespace fomod;

#if defined(__GNUC__) && !defined(_WIN32)
#pragma GCC visibility push(default)
#endif
namespace ModInstaller::Native
{
    extern "C"
    {
        void *__cdecl common_alloc(size_t size)
        {
            try
            {
                return abi::Alloc(size);
            }
            catch (...)
            {
                return nullptr;
            }
        }

        void __cdecl common_dealloc(param_ptr *ptr)
        {
            abi::Free(ptr);
        }

        int32_t __cdecl common_alloc_alive_count()
        {
            return abi::AliveCount();
        }

        int32_t __cdecl set_default_file_system_callbacks()
        {
            filesystem::SetInstance(std::make_shared<DefaultFileSystem>());
            return 0;
        }

        int32_t __cdecl set_file_system_callbacks(param_ptr *p_owner,
                                                   return_value_data *(__cdecl p_read_file_content)(param_ptr *, param_string *, param_int, param_int),
                                                   return_value_json *(__cdecl p_read_directory_file_list)(param_ptr *, param_string *, param_string *, param_int),
                                                   return_value_json *(__cdecl p_read_directory_list)(param_ptr *, param_string *))
        {
            filesystem::SetInstance(std::make_shared<CallbackFileSystem>(p_owner, p_read_file_content, p_read_directory_file_list,
                                                                         p_read_directory_list));
            return 0;
        }

        int32_t __cdecl set_default_logging_callbacks()
        {
            logger::SetDefault();
            return 0;
        }

        int32_t __cdecl set_logging_callbacks(param_ptr *p_owner, param_int(__cdecl p_log)(param_ptr *, param_int, param_string *))
        {
            logger::SetCallback(p_owner, p_log);
            return 0;
        }

        int32_t __cdecl dispose_default_logger()
        {
            logger::Dispose();
            return 0;
        }

        void __cdecl log_message(param_int level, param_string *message)
        {
            logger::External(level, abi::ReadString(message));
        }

        return_value_ptr *__cdecl create_handler(
            param_ptr *p_owner, return_value_json *(__cdecl p_plugins_get_all)(param_ptr *, param_bool),
            return_value_string *(__cdecl p_context_get_app_version)(param_ptr *),
            return_value_string *(__cdecl p_context_get_current_game_version)(param_ptr *),
            return_value_string *(__cdecl p_context_get_extender_version)(param_ptr *, param_string *),
            return_value_void *(__cdecl p_ui_start_dialog)(param_ptr *, param_string *, param_json *, param_ptr *,
                                                           void(__cdecl *)(param_ptr *, param_int, param_int, param_json *, return_value_void *),
                                                           void(__cdecl *)(param_ptr *, param_bool, param_int, return_value_void *),
                                                           void(__cdecl *)(param_ptr *, return_value_void *)),
            return_value_void *(__cdecl p_ui_end_dialog)(param_ptr *),
            return_value_void *(__cdecl p_ui_update_state)(param_ptr *, param_json *, param_int))
        {
            logger::Scope log(u"CreateHandler");
            try
            {
                auto handler = std::make_shared<NativeHandler>(p_owner, p_plugins_get_all, p_context_get_app_version,
                                                               p_context_get_current_game_version, p_context_get_extender_version,
                                                               p_ui_start_dialog, p_ui_end_dialog, p_ui_update_state);
                const std::uintptr_t id = g_nextId.fetch_add(16);
                {
                    std::lock_guard lock(g_handlerMutex);
                    g_handlers[id] = handler;
                }
                return abi::PtrValue(reinterpret_cast<void *>(id));
            }
            catch (const std::exception &e)
            {
                log.Exception(e);
                return abi::PtrError(DescribeException(e));
            }
        }

        return_value_void *__cdecl dispose_handler(param_ptr *p_handle)
        {
            logger::Scope log(u"DisposeHandler");
            std::shared_ptr<NativeHandler> handler;
            {
                std::lock_guard lock(g_handlerMutex);
                const auto it = g_handlers.find(reinterpret_cast<std::uintptr_t>(p_handle));
                if (p_handle == nullptr || it == g_handlers.end())
                    return abi::VoidError(u"Handler is null or wrong!");
                handler = it->second;
                g_handlers.erase(it);
            }
            return abi::VoidValue();
        }

        return_value_json *__cdecl test_supported(param_json *p_mod_archive_file_list, param_json *p_allowed_types)
        {
            logger::Scope log(u"TestSupported");
            try
            {
                const auto files = p_mod_archive_file_list ? ParseStringArray(abi::ReadString(p_mod_archive_file_list), "TestSupported")
                                                           : std::nullopt;
                const auto allowed = p_allowed_types ? ParseStringArray(abi::ReadString(p_allowed_types), "TestSupported")
                                                     : std::nullopt;
                const SupportedResult result = TestSupported(files, allowed);
                return abi::JsonValue(SerializeSupportedResult(result.supported, result.requiredFiles));
            }
            catch (const std::exception &e)
            {
                log.Exception(e);
                return abi::JsonError(DescribeException(e));
            }
        }

        // Addition (not in the original library): see include/FomodValidator.h
        FOMOD_EXPORT_ADDITION return_value_json *__cdecl validate_fomod(param_json *p_mod_archive_file_list, param_json *p_stop_patterns,
                                                                        param_string *p_script_path)
        {
            logger::Scope log(u"ValidateFomod");
            try
            {
                const auto files = ParseStringArray(abi::ReadString(p_mod_archive_file_list), "ValidateFomod");
                if (!files) ThrowNullReference();
                ValidateOptions options;
                if (p_stop_patterns)
                    if (auto stops = ParseStringArray(abi::ReadString(p_stop_patterns), "ValidateFomod")) options.stopPatterns = std::move(*stops);
                const ustr scriptPath = abi::ReadString(p_script_path);
                const auto report = ValidateFomod(
                    *files,
                    [&](const ustr &file) { return filesystem::Instance()->ReadFileContent(path::Combine(scriptPath, file), 0, -1); },
                    options);
                return abi::JsonValue(SerializeReport(report));
            }
            catch (const std::exception &e)
            {
                log.Exception(e);
                return abi::JsonError(DescribeException(e));
            }
        }

        return_value_async *__cdecl install(param_ptr *p_handle, param_json *p_mod_archive_file_list, param_json *p_stop_patterns,
                                            param_string *p_plugin_path, param_string *p_script_path, param_json *p_preset,
                                            param_bool preselect, param_bool validate, param_ptr *p_callback_handler,
                                            void(__cdecl p_callback)(param_ptr *, return_value_json *))
        {
            logger::Scope log(u"Install");
            try
            {
                const auto handler = p_handle ? FindHandler(p_handle) : nullptr;
                if (!handler) return abi::AsyncError(u"Handler is null or wrong!");

                InstallRequest request;
                if (p_mod_archive_file_list)
                {
                    auto files = ParseStringArray(abi::ReadString(p_mod_archive_file_list), "Install");
                    if (!files) ThrowNullReference();
                    request.modArchiveFileList = std::move(*files);
                }
                else
                    ThrowNullReference();
                if (p_stop_patterns)
                {
                    auto stops = ParseStringArray(abi::ReadString(p_stop_patterns), "Install");
                    if (!stops) ThrowNullReference();
                    request.stopPatterns = std::move(*stops);
                }
                else
                    ThrowNullReference();
                if (p_plugin_path) request.pluginPath = abi::ReadString(p_plugin_path);
                request.scriptPath = abi::ReadString(p_script_path);
                if (p_preset)
                {
                    json preset = ParseJson(abi::ReadString(p_preset), "Install");
                    if (!preset.is_null()) request.preset = std::move(preset);
                }
                request.preselect = preselect == 1;
                request.validate = validate == 1;

                auto once = std::make_shared<std::atomic<bool>>(false);
                Install(std::move(request), handler, [p_callback, p_callback_handler, once](InstallOutcome outcome) {
                    if (once->exchange(true)) return;
                    return_value_json *result = nullptr;
                    switch (outcome.kind)
                    {
                    case InstallOutcome::Kind::Value:
                        result = abi::JsonValue(SerializeInstallResult(outcome.message, outcome.instructions));
                        break;
                    case InstallOutcome::Kind::Canceled:
                        logger::Log(logger::Level::Information, u"Install_Callback", u"Installation cancelled");
                        result = abi::JsonValue(std::nullopt);
                        break;
                    case InstallOutcome::Kind::Error:
                        logger::Log(logger::Level::Error, u"Install_Callback", outcome.error);
                        result = abi::JsonError(outcome.error);
                        break;
                    }
                    // Like Task.ContinueWith, deliver the result from another thread.
                    std::thread([p_callback, p_callback_handler, result] { p_callback(p_callback_handler, result); }).detach();
                });
                return abi::AsyncValue();
            }
            catch (const std::exception &e)
            {
                log.Exception(e);
                return abi::AsyncError(DescribeException(e));
            }
        }
    }
}
#if defined(__GNUC__) && !defined(_WIN32)
#pragma GCC visibility pop
#endif
