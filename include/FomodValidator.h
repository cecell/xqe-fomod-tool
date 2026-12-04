/*
 * Additions exported by the C++ build of ModInstaller.Native (not in the .NET build).
 * Same conventions as ModInstaller.Native.h: UTF-16 strings, results allocated with
 * common_alloc and released by the caller with common_dealloc.
 */
#ifndef FOMOD_VALIDATOR_H_
#define FOMOD_VALIDATOR_H_

#include "ModInstaller.Native.h"

#ifdef __cplusplus
namespace ModInstaller::Native
{
    extern "C"
    {
#endif

    /*
     * Validates the FOMOD in an archive.
     *   p_mod_archive_file_list  JSON string array, the same list install() takes
     *   p_stop_patterns          JSON string array or NULL (used for script.xml mods)
     *   p_script_path            folder the files are read from (through the file system
     *                            callbacks when set, else from disk), "" for the callbacks' root
     * Returns JSON: {"valid":bool,"loadable":bool,"scriptPath":"..","scriptVersion":"5.0",
     *   "errors":n,"warnings":n,"diagnostics":[{"severity":"error|warning|info","code":"FOMOD014",
     *   "message":"..","file":"..","line":n,"column":n}]}
     */
    return_value_json *__cdecl validate_fomod(param_json *p_mod_archive_file_list, param_json *p_stop_patterns,
                                              param_string *p_script_path);

#ifdef __cplusplus
    }
}
#endif

#endif
