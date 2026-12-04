#include "json.hpp"

#include "dotnet.hpp"

#include <cstdio>

namespace fomod
{
    namespace
    {
        // JsonDeserializationException > JsonException > the reader's or converter's exception
        enum class Cause { Syntax, Conversion, Shape };

        [[noreturn]] void ThrowDeserialization(uview text, const char *caller, const char *typeName, const std::string &detail,
                                               Cause cause)
        {
            const ustr message = Utf8ToUtf16(detail);
            const NetException json =
                cause == Cause::Syntax       ? NetException("System.Text.Json.JsonException", message,
                                                            NetException("System.Text.Json.JsonReaderException", message))
                : cause == Cause::Conversion ? NetException("System.Text.Json.JsonException", message,
                                                            NetException("System.InvalidOperationException", message))
                                             : NetException("System.Text.Json.JsonException", message);
            throw NetException("BUTR.NativeAOT.Shared.JsonDeserializationException",
                               u"Failed to deserialize! Caller: " + FromAscii(caller) + u", Type: " + FromAscii(typeName) +
                                   u"; Json: " + ustr(text) + u";",
                               json);
        }

        // Encoding.UTF8.GetBytes with an exception fallback
        void CheckTranscodable(uview text)
        {
            for (std::size_t i = 0; i < text.size(); ++i)
            {
                const char16_t c = text[i];
                const bool high = c >= 0xD800 && c <= 0xDBFF, low = c >= 0xDC00 && c <= 0xDFFF;
                if (high && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF)
                {
                    ++i;
                    continue;
                }
                if (high || low)
                {
                    char hex[8];
                    std::snprintf(hex, sizeof hex, "%04X", static_cast<unsigned>(c));
                    Throw("System.ArgumentException", u"Cannot transcode invalid UTF-16 string to UTF-8 JSON text.",
                          "System.Text.EncoderFallbackException",
                          u"Unable to translate Unicode character \\u" + FromAscii(hex) + u" at index " + ToString(static_cast<int>(i)) +
                              u" to specified code page.");
                }
            }
        }

        template <typename J>
        J Parse(uview text, const char *caller, const char *typeName)
        {
            CheckTranscodable(text);
            // nlohmann skips a byte order mark; System.Text.Json does not.
            if (!text.empty() && text[0] == 0xFEFF)
                ThrowDeserialization(text, caller, typeName, "'0xEF' is an invalid start of a value.", Cause::Syntax);
            try
            {
                return J::parse(Utf16ToUtf8(text));
            }
            catch (const nlohmann::json::exception &e)
            {
                // An escaped lone surrogate is valid JSON syntax to System.Text.Json; reading it
                // as a string is what fails.
                const std::string what = e.what();
                ThrowDeserialization(text, caller, typeName, what,
                                     what.find("surrogate") != std::string::npos ? Cause::Conversion : Cause::Syntax);
            }
        }
    }

    json ParseJson(uview text, const char *caller, const char *typeName)
    {
        return Parse<json>(text, caller, typeName);
    }

    ordered_json ParseOrderedJson(uview text, const char *caller, const char *typeName)
    {
        return Parse<ordered_json>(text, caller, typeName);
    }

    ustr JsonString(const json &j)
    {
        return Utf8ToUtf16(j.get_ref<const std::string &>());
    }

    ustr JsonString(const ordered_json &j)
    {
        return Utf8ToUtf16(j.get_ref<const std::string &>());
    }

    const ustr &NullItem()
    {
        static const ustr item(1, static_cast<char16_t>(0xDFFF));
        return item;
    }

    bool IsNullItem(const ustr &s)
    {
        return s.size() == 1 && s[0] == 0xDFFF;
    }

    std::optional<std::vector<ustr>> ParseStringArray(uview text, const char *caller)
    {
        const json j = ParseJson(text, caller, "System.String[]");
        if (j.is_null()) return std::nullopt;
        if (!j.is_array())
            ThrowDeserialization(text, caller, "System.String[]", "The JSON value could not be converted to System.String[].", Cause::Shape);
        const auto fail = [&] {
            ThrowDeserialization(text, caller, "System.String[]", "The JSON value could not be converted to System.String.", Cause::Conversion);
        };
        std::vector<ustr> out;
        out.reserve(j.size());
        for (const auto &item : j)
        {
            if (item.is_string())
                out.push_back(JsonString(item));
            else if (item.is_null())
                out.push_back(NullItem());
            else
                fail();
        }
        return out;
    }

    std::optional<std::vector<int>> ParseIntArray(uview text, const char *caller)
    {
        const json j = ParseJson(text, caller, "System.Int32[]");
        if (j.is_null()) return std::nullopt;
        std::vector<int> out;
        if (!j.is_array())
            ThrowDeserialization(text, caller, "System.Int32[]", "The JSON value could not be converted to System.Int32[].", Cause::Shape);
        const auto fail = [&] {
            ThrowDeserialization(text, caller, "System.Int32[]", "The JSON value could not be converted to System.Int32.", Cause::Conversion);
        };
        for (const auto &item : j)
        {
            if (!item.is_number_integer()) fail();
            const auto v = item.get<long long>();
            if (v < INT32_MIN || v > INT32_MAX) fail();
            out.push_back(static_cast<int>(v));
        }
        return out;
    }

    // ---------------------------------------------------------------------------------

    void JsonWriter::Separator()
    {
        if (m_afterName)
        {
            m_afterName = false;
            return;
        }
        if (!m_first.empty())
        {
            if (!m_first.back()) m_out.push_back(u',');
            m_first.back() = false;
        }
    }

    JsonWriter &JsonWriter::BeginObject()
    {
        Separator();
        m_out.push_back(u'{');
        m_first.push_back(true);
        return *this;
    }

    JsonWriter &JsonWriter::EndObject()
    {
        m_out.push_back(u'}');
        m_first.pop_back();
        return *this;
    }

    JsonWriter &JsonWriter::BeginArray()
    {
        Separator();
        m_out.push_back(u'[');
        m_first.push_back(true);
        return *this;
    }

    JsonWriter &JsonWriter::EndArray()
    {
        m_out.push_back(u']');
        m_first.pop_back();
        return *this;
    }

    JsonWriter &JsonWriter::Name(const char *name)
    {
        Separator();
        WriteEscaped(FromAscii(name));
        m_out.push_back(u':');
        m_afterName = true;
        return *this;
    }

    void JsonWriter::WriteEscaped(uview s)
    {
        static const char16_t *hex = u"0123456789ABCDEF";
        m_out.push_back(u'"');
        for (const char16_t c : s)
        {
            switch (c)
            {
            case u'\n': m_out += u"\\n"; continue;
            case u'\r': m_out += u"\\r"; continue;
            case u'\t': m_out += u"\\t"; continue;
            case u'\\': m_out += u"\\\\"; continue;
            case u'\b': m_out += u"\\b"; continue;
            case u'\f': m_out += u"\\f"; continue;
            default: break;
            }
            const bool allowed = c >= 0x20 && c < 0x7F && c != u'"' && c != u'&' && c != u'\'' && c != u'+' &&
                                 c != u'<' && c != u'>' && c != u'`';
            if (allowed)
                m_out.push_back(c);
            else
            {
                m_out += u"\\u";
                m_out.push_back(hex[(c >> 12) & 0xF]);
                m_out.push_back(hex[(c >> 8) & 0xF]);
                m_out.push_back(hex[(c >> 4) & 0xF]);
                m_out.push_back(hex[c & 0xF]);
            }
        }
        m_out.push_back(u'"');
    }

    JsonWriter &JsonWriter::String(uview value)
    {
        Separator();
        WriteEscaped(value);
        return *this;
    }

    JsonWriter &JsonWriter::StringOrNull(const nstr &value)
    {
        if (!value) return Null();
        return String(uview(*value));
    }

    JsonWriter &JsonWriter::Number(long long value)
    {
        Separator();
        m_out += ToString(value);
        return *this;
    }

    JsonWriter &JsonWriter::Bool(bool value)
    {
        Separator();
        m_out += value ? u"true" : u"false";
        return *this;
    }

    JsonWriter &JsonWriter::Null()
    {
        Separator();
        m_out += u"null";
        return *this;
    }

    JsonWriter &JsonWriter::Base64(const std::vector<std::uint8_t> &data)
    {
        static const char *tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string b64;
        std::size_t i = 0;
        for (; i + 2 < data.size(); i += 3)
        {
            const unsigned v = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
            b64 += tbl[(v >> 18) & 63];
            b64 += tbl[(v >> 12) & 63];
            b64 += tbl[(v >> 6) & 63];
            b64 += tbl[v & 63];
        }
        if (i < data.size())
        {
            unsigned v = data[i] << 16;
            if (i + 1 < data.size()) v |= data[i + 1] << 8;
            b64 += tbl[(v >> 18) & 63];
            b64 += tbl[(v >> 12) & 63];
            b64 += (i + 1 < data.size()) ? tbl[(v >> 6) & 63] : '=';
            b64 += '=';
        }
        return String(FromAscii(b64));
    }

    JsonWriter &JsonWriter::PropOpt(const char *name, const nstr &value)
    {
        if (!value) return *this;
        return Name(name).String(uview(*value));
    }

    JsonWriter &JsonWriter::PropStr(const char *name, uview value)
    {
        return Name(name).String(value);
    }

    JsonWriter &JsonWriter::PropInt(const char *name, long long value)
    {
        return Name(name).Number(value);
    }

    JsonWriter &JsonWriter::PropBool(const char *name, bool value)
    {
        return Name(name).Bool(value);
    }
}
