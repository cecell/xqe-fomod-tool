#include "regex.hpp"

#include "dotnet.hpp"

#define PCRE2_CODE_UNIT_WIDTH 16
#define PCRE2_STATIC
#include <pcre2.h>

namespace fomod
{
    struct NetRegex::Impl
    {
        pcre2_code *code = nullptr;
    };

    NetRegex::NetRegex(uview pattern, bool ignoreCase, bool singleline) : m_impl(std::make_unique<Impl>())
    {
        // .NET semantics: Unicode-aware classes and case folding, '.' excludes '\n' unless
        // Singleline, '$' also matches before a final newline (PCRE2 default).
        std::uint32_t options = PCRE2_UTF | PCRE2_UCP | PCRE2_MATCH_INVALID_UTF;
        if (ignoreCase) options |= PCRE2_CASELESS;
        if (singleline) options |= PCRE2_DOTALL;
        int errorCode = 0;
        PCRE2_SIZE errorOffset = 0;
        m_impl->code = pcre2_compile(reinterpret_cast<PCRE2_SPTR>(pattern.data()), pattern.size(), options, &errorCode,
                                     &errorOffset, nullptr);
        if (!m_impl->code)
        {
            PCRE2_UCHAR buffer[256];
            pcre2_get_error_message(errorCode, buffer, 256);
            ustr message(reinterpret_cast<const char16_t *>(buffer));
            Throw("System.Text.RegularExpressions.RegexParseException",
                  u"Invalid pattern '" + ustr(pattern) + u"' at offset " + ToString(static_cast<long long>(errorOffset)) +
                      u". " + message);
        }
        pcre2_jit_compile(m_impl->code, PCRE2_JIT_COMPLETE); // best effort
    }

    NetRegex::~NetRegex()
    {
        if (m_impl && m_impl->code) pcre2_code_free(m_impl->code);
    }

    std::vector<NetRegex::Group> NetRegex::Match(uview input) const
    {
        std::vector<Group> groups;
        pcre2_match_data *md = pcre2_match_data_create_from_pattern(m_impl->code, nullptr);
        const int rc = pcre2_match(m_impl->code, reinterpret_cast<PCRE2_SPTR>(input.data()), input.size(), 0, 0, md, nullptr);
        if (rc > 0)
        {
            const PCRE2_SIZE *ov = pcre2_get_ovector_pointer(md);
            const std::uint32_t count = pcre2_get_ovector_count(md);
            for (std::uint32_t i = 0; i < count; ++i)
            {
                Group g;
                if (static_cast<int>(i) < rc && ov[2 * i] != PCRE2_UNSET)
                {
                    g.success = true;
                    g.index = ov[2 * i];
                    g.length = ov[2 * i + 1] - ov[2 * i];
                }
                groups.push_back(g);
            }
        }
        pcre2_match_data_free(md);
        return groups;
    }

    bool NetRegex::IsMatch(uview input) const
    {
        return !Match(input).empty();
    }
}
