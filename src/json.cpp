#include "json.hpp"

#include "dotnet.hpp"

namespace fomod
{
    json ParseJson(uview text, const char *what)
    {
        try
        {
            return json::parse(Utf16ToUtf8(text));
        }
        catch (const json::exception &e)
        {
            Throw("BUTR.NativeAOT.Shared.JsonDeserializationException",
                  u"Failed to deserialize! Caller: " + FromAscii(what) + u"; Json: " + ustr(text) + u"; " +
                      Utf8ToUtf16(e.what()));
        }
    }

    ustr JsonString(const json &j)
    {
        return Utf8ToUtf16(j.get_ref<const std::string &>());
    }

    std::optional<std::vector<ustr>> ParseStringArray(uview text, const char *what)
    {
        const json j = ParseJson(text, what);
        if (j.is_null()) return std::nullopt;
        if (!j.is_array())
            Throw("BUTR.NativeAOT.Shared.JsonDeserializationException",
                  u"Failed to deserialize! Caller: " + FromAscii(what) + u", Type: System.String[]; Json: " + ustr(text) + u";");
        std::vector<ustr> out;
        out.reserve(j.size());
        for (const auto &item : j)
        {
            if (item.is_string())
                out.push_back(JsonString(item));
            else if (item.is_null())
                out.emplace_back();
            else
                Throw("BUTR.NativeAOT.Shared.JsonDeserializationException",
                      u"Failed to deserialize! Caller: " + FromAscii(what) + u", Type: System.String[]; Json: " + ustr(text) + u";");
        }
        return out;
    }

    std::optional<std::vector<int>> ParseIntArray(uview text, const char *what)
    {
        const json j = ParseJson(text, what);
        if (j.is_null()) return std::nullopt;
        std::vector<int> out;
        const auto fail = [&] {
            Throw("BUTR.NativeAOT.Shared.JsonDeserializationException",
                  u"Failed to deserialize! Caller: " + FromAscii(what) + u", Type: System.Int32[]; Json: " + ustr(text) + u";");
        };
        if (!j.is_array()) fail();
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
