// Works out a first installer for a mod from how its files are laid out and what its plugins need:
// what is always installed, what are alternatives, which plugins are patches and for which mods.
//
// Every guess that could reasonably go another way is a numbered question with the guess as its
// answer. The same questions serve a person at the console, an agent passing --answer, and an
// answer file; answering one and running again gives the installer that follows from it.
#pragma once

#include "analysis.hpp"
#include "project.hpp"

#include <map>
#include <string>
#include <vector>

namespace fomod::infer
{
    // Masters, as far as they could be read.
    struct Masters
    {
        std::map<std::string, std::vector<std::string>> own;   // plugin path in the mod (strings::Key) -> masters
        std::map<std::string, std::vector<std::string>> other; // another mod's plugin (lower-case name) -> masters
    };

    struct Question
    {
        std::string id;                   // "pages", "when:Patches/MyMod - Lux.esp"...
        std::string text;
        std::vector<std::string> choices; // numbered from 1 for the user
        bool many = false;                // any number of choices, also none
        std::vector<int> answer;          // indexes into choices: what was answered, else the guess
        bool answered = false;
        bool sure = true;                 // false: worth confirming
    };

    using Answers = std::map<std::string, std::vector<int>>; // question id -> indexes into choices

    struct Result
    {
        project::json project;
        std::vector<Question> questions;  // in the order to ask them
        std::vector<std::string> notes;   // things it saw and couldn't place
    };

    // `name` is the mod's. `files` are relative to the mod folder. Answers to questions that
    // don't come up are ignored, as are choices out of range.
    Result Infer(const std::string &name, const std::vector<analysis::ModFile> &files, const Masters &masters, const Answers &answers);

    // The masters of the mod's plugins that aren't part of the mod or the base game (lower case):
    // the plugins whose own masters help (Masters::other).
    std::vector<std::string> OutsideMasters(const std::vector<analysis::ModFile> &files, const Masters &masters);
}
