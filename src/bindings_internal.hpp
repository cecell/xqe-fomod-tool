#pragma once

#ifndef _WIN32
// The generated header spells calling conventions as __cdecl, which only means something
// on 32-bit Windows.
#ifndef __cdecl
#define __cdecl
#endif
#endif

#include "ModInstaller.Native.h"
#include "dotnet.hpp"
#include "json.hpp"
#include "text.hpp"

namespace fomod::abi
{
    void *Alloc(std::size_t size);
    void Free(void *p);
    int AliveCount();
    char16_t *CopyString(uview s);
    char16_t *CopyString(const nstr &s);
    ustr ReadString(const char16_t *p);

    ModInstaller::Native::return_value_json *JsonValue(const nstr &v);
    ModInstaller::Native::return_value_json *JsonError(uview e);
}
