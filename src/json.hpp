// JSON in and out.
//
// Input: nlohmann::json (UTF-8) parses what the host passes in.
// Output: JsonWriter reproduces System.Text.Json's output for the options ModInstaller.Native
// serialises with (camelCase names in declaration order, nulls omitted, no indentation,
// JavaScriptEncoder.Create(UnicodeRanges.BasicLatin) escaping), so payloads are
// byte-identical to the original library's.
#pragma once

#include "text.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <vector>

namespace fomod
{
    using json = nlohmann::json;
    using ordered_json = nlohmann::ordered_json; // keeps document order (presets)

    // BUTR.NativeAOT.Shared's DeserializeJson: UTF-16 text to JSON. A malformed document is a
    // JsonDeserializationException (naming the caller and the target type) with the
    // JsonException inside; a lone surrogate fails the UTF-8 conversion first
    // (ArgumentException).
    json ParseJson(uview text, const char *caller, const char *typeName);
    ordered_json ParseOrderedJson(uview text, const char *caller, const char *typeName);
    // string[]: JSON null -> nullopt; a null item becomes NullItem().
    std::optional<std::vector<ustr>> ParseStringArray(uview text, const char *caller);
    std::optional<std::vector<int>> ParseIntArray(uview text, const char *caller);
    ustr JsonString(const json &j); // j must be a string
    ustr JsonString(const ordered_json &j);

    // A null item of a deserialised string[]. It cannot be a real item: input with a lone
    // surrogate is rejected. Code that would dereference the item throws
    // NullReferenceException (IsNullItem).
    const ustr &NullItem();
    bool IsNullItem(const ustr &s);

    class JsonWriter
    {
    public:
        JsonWriter &BeginObject();
        JsonWriter &EndObject();
        JsonWriter &BeginArray();
        JsonWriter &EndArray();
        JsonWriter &Name(const char *name);
        JsonWriter &String(uview value);
        JsonWriter &StringOrNull(const nstr &value);
        JsonWriter &Number(long long value);
        JsonWriter &Bool(bool value);
        JsonWriter &Null();
        JsonWriter &Base64(const std::vector<std::uint8_t> &data);

        // property helpers that apply JsonIgnoreCondition.WhenWritingNull
        JsonWriter &PropOpt(const char *name, const nstr &value); // omitted when null
        JsonWriter &PropStr(const char *name, uview value);
        JsonWriter &PropInt(const char *name, long long value);
        JsonWriter &PropBool(const char *name, bool value);

        const ustr &Str() const { return m_out; }

    private:
        void Separator();
        void WriteEscaped(uview s);

        ustr m_out;
        std::vector<bool> m_first; // per open container: next item is the first
        bool m_afterName = false;
    };
}
