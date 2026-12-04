#include "instruction.hpp"

#include "dotnet.hpp"

namespace fomod
{
    namespace
    {
        // Instruction.forceRelative: strip leading directory separators.
        ustr ForceRelative(const ustr &input)
        {
            std::size_t i = 0;
            while (i < input.size() &&
                   (input[i] == path::DirectorySeparatorChar || input[i] == path::AltDirectorySeparatorChar))
                ++i;
            return input.substr(i);
        }
    }

    Instruction Instruction::CreateCopy(const ustr &source, const ustr &destination, int priority)
    {
        Instruction i;
        i.type = u"copy";
        i.source = source;
        i.destination = ForceRelative(destination);
        i.priority = priority;
        return i;
    }

    Instruction Instruction::CreateMKDir(const ustr &destination)
    {
        Instruction i;
        i.type = u"mkdir";
        i.destination = ForceRelative(destination);
        return i;
    }

    Instruction Instruction::EnableAllPlugins()
    {
        Instruction i;
        i.type = u"enableallplugins";
        return i;
    }

    Instruction Instruction::InstallError(const ustr &severity, const ustr &message)
    {
        Instruction i;
        i.type = u"error";
        i.source = message;
        i.value = severity;
        return i;
    }

    void WriteInstruction(JsonWriter &w, const Instruction &i)
    {
        w.BeginObject();
        w.PropOpt("type", i.type);
        w.PropOpt("source", i.source);
        w.PropOpt("destination", i.destination);
        w.PropOpt("section", i.section);
        w.PropOpt("key", i.key);
        w.PropOpt("value", i.value);
        if (i.data) w.Name("data").Base64(*i.data);
        w.PropInt("priority", i.priority);
        w.EndObject();
    }

    ustr SerializeInstallResult(const ustr &message, const std::vector<Instruction> &instructions)
    {
        JsonWriter w;
        w.BeginObject();
        w.PropStr("message", message);
        w.Name("instructions").BeginArray();
        for (const auto &i : instructions) WriteInstruction(w, i);
        w.EndArray();
        w.EndObject();
        return w.Str();
    }

    ustr SerializeSupportedResult(bool supported, const std::vector<ustr> &requiredFiles)
    {
        JsonWriter w;
        w.BeginObject();
        w.PropBool("supported", supported);
        w.Name("requiredFiles").BeginArray();
        for (const auto &f : requiredFiles) w.String(uview(f));
        w.EndArray();
        w.EndObject();
        return w.Str();
    }
}
