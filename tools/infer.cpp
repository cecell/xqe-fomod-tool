#include "infer.hpp"

#include "strings.hpp"

#include <algorithm>
#include <functional>
#include <numeric>
#include <optional>
#include <set>

namespace fomod::infer
{
    namespace
    {
        using namespace strings;
        using json = project::json;

        // ---- what the files are ----------------------------------------------------------------
        const std::set<std::string> kPlugins{"esp", "esm", "esl"};
        const std::set<std::string> kBase{"skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm"};
        const std::string kUssep = "unofficial skyrim special edition patch.esp";
        // The folders the game and its tools read in Data. From what published mods install.
        const std::set<std::string> kDataDirs{
            "meshes", "textures", "sound", "music", "scripts", "source", "interface", "skse", "seq", "strings", "grass", "lodsettings",
            "shadersfx", "video", "dialogueviews", "calientetools", "nemesis_engine", "pandora_engine", "mcm", "netscriptframework", "distantlod",
            "dyndolod", "lightplacer", "pbrnifpatcher", "pbrtexturesets", "particlelights", "bashtags", "seasons", "mapmarkers", "mapweathers",
            "headpartwhitelist", "prismaui", "magelight", "effigy", "mcmrecorder", "reqtificator", "dragonbornvoiceover", "draconato", "lsdata",
            "f4se", "nvse"};
        // what Bethesda's meshes and textures folders hold: a folder laid out like this belongs under one of them
        const std::set<std::string> kAssetDirs{
            "actors", "architecture", "armor", "clothes", "clutter", "creationclub", "critters", "cubemaps", "dlc01", "dlc02", "dungeons", "effects",
            "furniture", "landscape", "lod", "magic", "markers", "plants", "setdressing", "sky", "terrain", "traps", "water", "weapons"};
        const std::set<std::string> kDocs{"txt", "md", "rtf", "pdf", "doc", "docx", "htm", "html", "url", "png", "jpg", "jpeg", "gif", "bmp",
                                          "webp", "bak", "log", "db"};
        const std::set<std::string> kPictures{"png", "jpg", "jpeg", "gif", "bmp", "webp", "ico", "psd", "kra", "xcf", "db"};
        // configuration files other mods read from Data itself ("<plugin or mod>_SWAP.ini")
        const std::vector<std::string> kDataInis{"_swap.ini", "_distr.ini", "_kid.ini", "_flm.ini", "_anio.ini", "_desc.ini", "_srd.ini", "_srd.yaml", "_cont.ini",
                                                "_enbl.ini", "_skse.ini"};

        bool EndsWithText(const std::string &s, const std::string &end)
        {
            return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
        }

        bool IsPlugin(const std::string &path) { return kPlugins.count(Ext(path)) != 0; }

        bool IsDataFile(const std::string &key)
        {
            const std::string ext = Ext(key);
            if (kPlugins.count(ext) || ext == "bsa" || ext == "ba2") return true;
            return std::any_of(kDataInis.begin(), kDataInis.end(), [&](const std::string &end) { return EndsWithText(key, end); });
        }

        std::string Stem(const std::string &path)
        {
            const std::string name = FileName(path);
            const auto p = name.find_last_of('.');
            return p == std::string::npos ? name : name.substr(0, p);
        }

        bool IsCreationClub(const std::string &plugin)
        {
            return StartsWith(plugin, "cc") && plugin.size() > 10 && plugin.find("sse") != std::string::npos;
        }

        // The Creation Club content every game from 1.6 on has: says nothing about a user's mods.
        bool IsFreeContent(const std::string &plugin)
        {
            return plugin == "ccbgssse001-fish.esm" || plugin == "ccbgssse025-advdsgs.esm" || plugin == "ccbgssse037-curios.esl" ||
                   plugin == "ccqdrsse001-survivalmode.esl" || plugin == "_resourcepack.esl";
        }

        // Plugins that only hold things other plugins use: needed, but not what a patch is for.
        bool IsResource(const std::string &plugin)
        {
            return plugin.find("resource") != std::string::npos || plugin.find("master plugin") != std::string::npos || plugin == "_resourcepack.esl";
        }

        // ---- words ---------------------------------------------------------------------------------
        bool WordChar(char c)
        {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || static_cast<unsigned char>(c) >= 0x80;
        }

        std::vector<std::string> Words(const std::string &s)
        {
            std::vector<std::string> out;
            std::string word;
            for (char c : Lower(s))
                if (WordChar(c))
                    word += c;
                else if (c != '\'' && !word.empty())
                {
                    out.push_back(word);
                    word.clear();
                }
            if (!word.empty()) out.push_back(word);
            return out;
        }

        bool HasWord(const std::string &s, std::initializer_list<const char *> words)
        {
            for (const auto &w : Words(s))
                for (const char *x : words)
                    if (w == x) return true;
            return false;
        }

        bool SaysPatch(const std::string &s)
        {
            return HasWord(s, {"patch", "patches", "consistency", "compat", "compatibility", "navpatch", "hotfix"});
        }

        // For comparing titles: without "patch", "the", "and" and punctuation.
        std::string Plain(const std::string &s)
        {
            std::string out;
            for (const auto &w : Words(s))
                if (w != "patch" && w != "patches" && w != "the" && w != "and") out += w;
            return out;
        }

        std::string Trimmed(const std::string &s, const char *what = " \t-_")
        {
            const auto a = s.find_first_not_of(what);
            if (a == std::string::npos) return "";
            return s.substr(a, s.find_last_not_of(what) - a + 1);
        }

        // "MyMod - Lux patch" -> {"MyMod", "Lux"}: the parts of a file's name, without the word "patch".
        std::vector<std::string> Segments(const std::string &stem)
        {
            std::vector<std::string> out;
            std::size_t from = 0;
            while (from <= stem.size())
            {
                auto to = stem.find(" - ", from);
                if (to == std::string::npos) to = stem.size();
                std::string part = Trimmed(stem.substr(from, to - from));
                for (const char *word : {" patches", " patch", " navpatch"})
                    if (EndsWithText(Lower(part), word)) part = Trimmed(part.substr(0, part.size() - std::string(word).size()));
                if (!part.empty() && Lower(part) != "patch" && Lower(part) != "patches") out.push_back(part);
                from = to + 3;
            }
            if (out.empty()) out.push_back(stem);
            return out;
        }

        // "10 Textures 2K" -> "Textures 2K"; "01_Main" -> "Main"
        std::string WithoutNumber(const std::string &s)
        {
            std::size_t i = 0;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
            if (i == 0 || i > 3 || i == s.size() || (s[i] != ' ' && s[i] != '_' && s[i] != '-' && s[i] != '.')) return s;
            const std::string rest = Trimmed(s.substr(i), " \t-_.");
            return rest.empty() ? s : rest;
        }

        std::string Joined(const std::vector<std::string> &parts, std::size_t from)
        {
            std::string out;
            for (std::size_t i = from; i < parts.size(); ++i) out += (out.empty() ? "" : " - ") + parts[i];
            return out;
        }

        bool LessName(const std::string &a, const std::string &b)
        {
            const int c = CompareOrdinalIgnoreCase(Utf8ToUtf16(a), Utf8ToUtf16(b));
            return c != 0 ? c < 0 : a < b;
        }

        // ---- a mod's folders and the pieces they hold -------------------------------------------------
        struct Node
        {
            std::string path; // as listed; "" for the mod folder
            std::map<std::string, Node> dirs; // lower-case name -> folder
            std::vector<std::size_t> files;
        };

        // Something that is installed or not as a whole.
        struct Piece
        {
            enum class Kind { Always, Option, Alternative, Patch } kind = Kind::Option;
            std::string id;                       // the folder or plugin it is: stable, for question ids
            std::string title;                    // what to call it
            std::string parent;                   // folder it sits in (lower case)
            std::vector<json> items;              // file/folder items
            std::vector<std::size_t> plugins;     // indexes into the mod's files
            std::map<std::string, std::size_t> installs; // where (lower case) -> file
            std::vector<std::string> tests;       // masters that must be active for it, as written
            std::vector<std::string> needs;       // the ones that mean something to the user: what it is for
            std::vector<std::size_t> builds;      // patches of this mod it builds on (indexes into the pieces)
            std::vector<std::size_t> after;       // options of this mod it needs, chosen on an earlier page
            bool remembered = false;              // others look at whether it was chosen: it sets a flag
            std::set<std::string> raw;            // its plugins' masters, lower case, without the game's
            int page = -1;                        // which target's page
            std::string section;                  // heading on the shared page: a target without a page
            int group = -1;                       // which set of alternatives
            std::string choice;                   // plugins of one folder the user picks one of
        };

        struct Target
        {
            std::string title;   // "JKs Bee and Barb"
            std::string prefix;  // the same, as its patches' names start
            std::set<std::string> hubs;   // the masters most of its patches share, lower case
            std::set<std::string> common; // the masters they all have: they tell no patch from another
            std::string plugin;  // the one that is the mod itself, lower case
            std::vector<std::string> needs; // the ones that say the user has what the page is for, as written
            std::vector<std::size_t> pieces;
        };

        class Builder
        {
        public:
            Builder(const std::string &name, const std::vector<analysis::ModFile> &files, const Masters &masters, const Answers &answers)
                : m_name(name), m_files(files), m_masters(masters), m_answers(answers)
            {
            }

            Result Run()
            {
                for (const auto &[path, masters] : m_masters.own)
                    for (const auto &m : masters) m_mastersByName[FileName(path)].insert(Lower(m));
                ReadTree();
                ClassifyPlugins();
                Walk(m_root);
                TidyFomod();
                Walk(m_fomod);
                MergeExtras();
                FindAlternatives(true);
                AskAlways();
                FindAlternatives(false); // what the answer made a choice can be a version of another
                PlanPages();
                FindNeeds();
                Write();
                return std::move(m_result);
            }

            std::set<std::string> m_ownNames; // this mod's plugins, lower case

            void ReadTree()
            {
                for (std::size_t i = 0; i < m_files.size(); ++i)
                {
                    const std::string key = Key(m_files[i].path);
                    const std::string name = FileName(key);
                    const bool inFomod = StartsWith(key, "fomod/");
                    if (inFomod && DirOf(key) == "fomod" && analysis::IsInstallerFile(key)) continue;
                    if (name == "meta.ini" || name == "thumbs.db" || name == "desktop.ini" || name == ".ds_store" || StartsWith(key, ".git/")) continue;
                    Node *node = inFomod ? &m_fomod : &m_root;
                    const std::string path = Slashes(m_files[i].path);
                    if (inFomod && m_fomod.path.empty()) m_fomod.path = path.substr(0, path.find('/'));
                    for (std::size_t from = inFomod ? path.find('/') + 1 : 0, to; (to = path.find('/', from)) != std::string::npos; from = to + 1)
                    {
                        const std::string part = path.substr(from, to - from);
                        std::string lower = Lower(part);
                        // two names that only Unicode's lower case makes the same are two folders
                        if (const auto it = node->dirs.find(lower);
                            it != node->dirs.end() && CompareOrdinalIgnoreCase(Utf8ToUtf16(FileName(it->second.path)), Utf8ToUtf16(part)) != 0)
                            lower += "\x01" + part;
                        Node &next = node->dirs[lower];
                        if (next.path.empty()) next.path = path.substr(0, to);
                        node = &next;
                    }
                    node->files.push_back(i);
                    if (IsPlugin(key)) m_ownNames.insert(name);
                }
            }

        private:
            const std::string &m_name;
            const std::vector<analysis::ModFile> &m_files;
            const Masters &m_masters;
            const Answers &m_answers;
            Result m_result;
            Node m_root;
            Node m_fomod; // what is in fomod/ besides the installer: some authors keep every option there
            bool m_beside = false; // the mod folder holds files of the mod too
            std::set<std::size_t> m_patches;    // plugins that only some users want
            std::set<std::size_t> m_referenced; // plugins another of the mod's plugins has as a master
            std::vector<Piece> m_pieces;
            std::vector<Target> m_targets;
            std::map<std::string, std::string> m_names; // lower-case plugin -> as a master list writes it
            std::vector<std::string> m_unplaced;
            std::map<std::string, std::set<std::string>> m_closure;
            std::map<std::string, std::set<std::string>> m_mastersByName; // this mod's plugins (lower case)

            const std::string &PathOf(std::size_t file) const { return m_files[file].path; }

            // ---- questions -----------------------------------------------------------------------
            std::vector<int> Ask(Question q)
            {
                const auto it = m_answers.find(q.id);
                if (it != m_answers.end())
                {
                    std::vector<int> valid = it->second;
                    std::sort(valid.begin(), valid.end());
                    valid.erase(std::unique(valid.begin(), valid.end()), valid.end());
                    const bool inRange = valid.empty() || (valid.front() >= 0 && valid.back() < static_cast<int>(q.choices.size()));
                    if (inRange && (q.many || valid.size() == 1))
                    {
                        q.answer = valid;
                        q.answered = q.sure = true;
                    }
                }
                auto answer = q.answer;
                m_result.questions.push_back(std::move(q));
                return answer;
            }

            // ---- plugins ---------------------------------------------------------------------------
            const std::vector<std::string> *MastersOf(std::size_t file) const
            {
                const auto it = m_masters.own.find(Key(PathOf(file)));
                return it == m_masters.own.end() ? nullptr : &it->second;
            }

            // Which plugins are patches (an option each) and which are the mod itself.
            void ClassifyPlugins()
            {
                std::vector<std::size_t> plugins;
                std::map<std::string, std::vector<std::size_t>> byName;
                for (std::size_t i = 0; i < m_files.size(); ++i)
                    if (IsPlugin(PathOf(i)))
                    {
                        plugins.push_back(i);
                        byName[Lower(FileName(Slashes(PathOf(i))))].push_back(i);
                    }
                for (std::size_t i : plugins)
                    if (const auto *masters = MastersOf(i))
                        for (const auto &m : *masters)
                        {
                            m_names.emplace(Lower(m), m);
                            if (const auto it = byName.find(Lower(m)); it != byName.end()) m_referenced.insert(it->second.begin(), it->second.end());
                        }
                if (byName.size() < 2) return; // one plugin (or builds of one) is the mod

                std::vector<std::size_t> unclear;
                std::size_t clearlyMain = 0;
                for (std::size_t i : plugins)
                {
                    const bool named = SaysPatch(Stem(Slashes(PathOf(i))));
                    const auto *masters = MastersOf(i);
                    bool sibling = false, outside = false, half = false;
                    const std::string stem = Lower(Stem(Slashes(PathOf(i))));
                    if (masters)
                        for (const auto &m : *masters)
                        {
                            const std::string key = Lower(m);
                            if (kBase.count(key)) continue;
                            if (byName.count(key))
                            {
                                sibling = true;
                                half = half || StartsWith(Stem(key), stem); // "MyMod.esp" on "MyMod.esm" or "MyMod_Core.esm": one mod
                            }
                            else if (key != kUssep && !IsResource(key) && !IsCreationClub(key)) outside = true;
                        }
                    if (named || (sibling && (outside || !half)))
                        m_patches.insert(i); // also the mod's own add-ons: nobody can't use the mod without them
                    else if (m_referenced.count(i) || !outside)
                        ++clearlyMain;
                    else
                        unclear.push_back(i);
                }
                // needs another mod, isn't called a patch, nothing here needs it
                if (clearlyMain > 0 || m_patches.size() >= unclear.size() * 2) m_patches.insert(unclear.begin(), unclear.end());
                else if (unclear.size() >= 3) m_patches.insert(unclear.begin(), unclear.end());
            }

            // ---- pieces ----------------------------------------------------------------------------
            static bool IsDataRoot(const Node &n, const std::vector<analysis::ModFile> &files)
            {
                for (const auto &[name, _] : n.dirs)
                    if (kDataDirs.count(name)) return true;
                for (std::size_t f : n.files)
                    if (IsDataFile(Key(files[f].path))) return true;
                return false;
            }

            // "01 - Meshes - CBBE/armor/..." holds what goes into meshes/: the folder its contents belong
            // in, when the names leave no doubt, else "".
            std::string PartOf(const Node &n) const
            {
                const std::function<bool(const Node &)> whole = [&](const Node &d) {
                    return IsDataRoot(d, m_files) || std::any_of(d.dirs.begin(), d.dirs.end(), [&](const auto &x) { return whole(x.second); });
                };
                if (whole(n)) return "";
                std::vector<std::size_t> all;
                AllFiles(n, all);
                std::string into;
                for (std::size_t f : all)
                {
                    const std::string ext = Ext(PathOf(f));
                    if (kDocs.count(ext)) continue;
                    const std::string where = ext == "dds" ? "textures" : ext == "nif" || ext == "tri" || ext == "hkx" || ext == "kf" ? "meshes"
                                              : ext == "pex" ? "scripts" : ext == "fuz" || ext == "wav" || ext == "xwm" ? "sound" : "";
                    if (where.empty() || (!into.empty() && into != where)) return "";
                    into = where;
                }
                if (into.empty()) return "";
                const std::string name = FileName(n.path);
                const bool named = into == "textures" ? HasWord(name, {"texture", "textures"}) : into == "meshes" ? HasWord(name, {"mesh", "meshes"})
                                   : into == "scripts" ? HasWord(name, {"script", "scripts"}) : HasWord(name, {"sound", "sounds"});
                const bool laidOut = (into == "textures" || into == "meshes") && !n.dirs.empty() &&
                                     std::all_of(n.dirs.begin(), n.dirs.end(), [](const auto &d) { return kAssetDirs.count(d.first) != 0; });
                const bool loose = std::any_of(n.files.begin(), n.files.end(), [&](std::size_t f) { return !kDocs.count(Ext(PathOf(f))); });
                if (laidOut && !loose) return into;
                // named for it: its own folders must not be choices ("Textures/2K/...")
                const bool choices = std::any_of(n.dirs.begin(), n.dirs.end(), [](const auto &d) {
                    return !kAssetDirs.count(d.first) && (WithoutNumber(d.first) != d.first || HasWord(d.first, {"1k", "2k", "4k", "8k", "512", "1024", "2048", "4096"}));
                });
                return named && !loose && !choices ? into : "";
            }

            bool HoldsDataRoot(const Node &n) const
            {
                if (IsDataRoot(n, m_files) || !PartOf(n).empty()) return true;
                return std::any_of(n.dirs.begin(), n.dirs.end(), [&](const auto &d) { return HoldsDataRoot(d.second); });
            }

            bool OnlyDocs(const Node &n) const
            {
                for (std::size_t f : n.files)
                    if (!kDocs.count(Ext(PathOf(f)))) return false;
                return std::all_of(n.dirs.begin(), n.dirs.end(), [&](const auto &d) { return OnlyDocs(d.second); });
            }

            // The mod folder and fomod/ hold more than what is installed, so neither can be a folder item.
            bool IsTop(const Node &n) const { return &n == &m_root || &n == &m_fomod; }
            bool IsTop(const Piece &p) const { return p.id.empty() || p.id == m_fomod.path; }

            // What lies there without a folder of its own is the mod itself, unless fomod/ only adds to it.
            bool IsMain(const Node &n) const { return &n == &m_root || (&n == &m_fomod && !m_beside); }

            // A path without the "fomod/" it starts with, which says nothing about what it is.
            std::string OutsideFomod(const std::string &path) const
            {
                if (m_fomod.path.empty()) return path;
                if (path == m_fomod.path) return "";
                return StartsWith(path, m_fomod.path + "/") ? path.substr(m_fomod.path.size() + 1) : path;
            }

            // Leaves only the mod's own files in fomod/: not the installer's pictures and what they were made from.
            void TidyFomod()
            {
                const std::function<bool(const Node &)> pictures = [&](const Node &d) {
                    return std::all_of(d.files.begin(), d.files.end(), [&](std::size_t f) { return kPictures.count(Ext(PathOf(f))) != 0; }) &&
                           std::all_of(d.dirs.begin(), d.dirs.end(), [&](const auto &x) { return pictures(x.second); });
                };
                const std::function<bool(const Node &)> game = [&](const Node &d) {
                    return std::any_of(d.files.begin(), d.files.end(), [&](std::size_t f) { return analysis::IsGameFile(PathOf(f)); }) ||
                           std::any_of(d.dirs.begin(), d.dirs.end(), [&](const auto &x) { return kDataDirs.count(x.first) != 0 || game(x.second); });
                };
                // with the mod's files in the mod folder, "fomod/textures" is no second Data folder: it holds
                // textures to choose from, under names of their own
                m_beside = HoldsDataRoot(m_root);
                for (auto it = m_fomod.dirs.begin(); it != m_fomod.dirs.end();)
                {
                    const bool data = kDataDirs.count(it->first) != 0;
                    const bool drop = pictures(it->second) || !(data || game(it->second));
                    if (!drop && data && m_beside) m_unplaced.push_back(it->second.path + "/");
                    it = drop || (data && m_beside) ? m_fomod.dirs.erase(it) : std::next(it);
                }
            }

            void AllFiles(const Node &n, std::vector<std::size_t> &out) const
            {
                out.insert(out.end(), n.files.begin(), n.files.end());
                for (const auto &[_, d] : n.dirs) AllFiles(d, out);
            }

            // The path below a folder. By its parts: changing case can change a name's length.
            static std::string Below(const std::string &path, const std::string &folder)
            {
                if (folder.empty()) return path;
                std::size_t at = 0;
                for (auto parts = std::count(folder.begin(), folder.end(), '/') + 1; parts > 0; --parts) at = path.find('/', at) + 1;
                return path.substr(at);
            }

            // Which plugin of a folder a file there belongs to ("MyMod - Textures.bsa", "seq/MyMod.seq",
            // "meshes/.../MyMod.esp/..."), by the longest name that fits.
            struct Owners
            {
                std::map<std::string, std::size_t> byName, byStem; // lower case

                std::optional<std::size_t> Of(const std::string &rel) const
                {
                    const std::string name = FileName(rel), dir = DirOf(rel);
                    if (dir.empty() && IsPlugin(rel)) return std::nullopt;
                    std::string part;
                    const bool config = StartsWith(rel, "mcm/config/");
                    for (char c : dir + (dir.empty() ? "" : "/"))
                    {
                        if (c != '/')
                        {
                            part += c;
                            continue;
                        }
                        if (const auto it = byName.find(part); it != byName.end()) return it->second;
                        if (config)
                            if (const auto it = byStem.find(part); it != byStem.end()) return it->second;
                        part.clear();
                    }
                    if (!dir.empty() && dir != "seq" && dir != "strings" && dir != "interface/translations") return std::nullopt;
                    for (std::size_t at = name.size(); at-- > 1;)
                        if (name[at] == '.' || name[at] == '_' || StartsWith(name.substr(at), " - textures."))
                            if (const auto it = byStem.find(name.substr(0, at)); it != byStem.end()) return it->second;
                    return std::nullopt;
                }
            };

            Piece NewPiece(const std::string &path) const
            {
                Piece p;
                p.id = path;
                std::string folder = path;
                if (Lower(FileName(folder)) == "data" && !DirOf(folder).empty()) folder = DirOf(folder);
                folder = OutsideFomod(folder);
                p.title = IsPlugin(path) ? Stem(path) : WithoutNumber(FileName(folder));
                p.parent = Lower(DirOf(folder));
                return p;
            }

            void AddFile(Piece &p, std::size_t file, const std::string &root)
            {
                const std::string path = Slashes(PathOf(file)), rel = Below(path, root);
                p.installs[Lower(rel)] = file;
                if (IsPlugin(path) && DirOf(rel).empty()) p.plugins.push_back(file);
            }

            static json FileItem(const std::string &path, const std::string &dest) { return json{{"file", path}, {"destination", dest}}; }
            static json FolderItem(const std::string &path, const std::string &dest) { return json{{"folder", path}, {"destination", dest}}; }

            void Walk(const Node &n)
            {
                if (!IsDataRoot(n, m_files))
                {
                    if (const std::string into = PartOf(n); !into.empty())
                    {
                        Piece p = NewPiece(n.path);
                        // the mod folder itself can't be a folder item
                        if (!IsTop(n)) p.items.push_back(FolderItem(n.path, into));
                        else
                            for (const auto &[_, d] : n.dirs) p.items.push_back(FolderItem(d.path, into + "/" + FileName(d.path)));
                        std::vector<std::size_t> all;
                        AllFiles(n, all);
                        for (std::size_t f : all) p.installs[into + "/" + Lower(Below(Slashes(PathOf(f)), n.path))] = f;
                        p.kind = SaysPatch(FileName(p.parent)) ? Piece::Kind::Patch : IsMain(n) || IsCore(p) ? Piece::Kind::Always : Piece::Kind::Option;
                        m_pieces.push_back(std::move(p));
                        return;
                    }
                    for (std::size_t f : n.files)
                        if (!kDocs.count(Ext(PathOf(f)))) m_unplaced.push_back(PathOf(f));
                    for (const auto &[_, d] : n.dirs)
                        if (HoldsDataRoot(d)) Walk(d);
                        else if (!OnlyDocs(d)) m_unplaced.push_back(d.path + "/");
                    return;
                }
                // folders beside the game's own that hold pieces themselves ("Patches/" next to the main files)
                std::vector<const Node *> inner, content;
                for (const auto &[name, d] : n.dirs)
                    if (!kDataDirs.count(name) && HoldsDataRoot(d)) inner.push_back(&d);
                    else if (kDataDirs.count(name)) content.push_back(&d);
                    else if (OnlyDocs(d) && IsTop(n)) continue; // screenshots and the like
                    else if (IsTop(n)) m_unplaced.push_back(d.path + "/");
                    else content.push_back(&d);

                std::vector<std::size_t> patches, files;
                for (std::size_t f : n.files)
                    if (m_patches.count(f)) patches.push_back(f);
                    else if (!IsTop(n) || !kDocs.count(Ext(PathOf(f)))) files.push_back(f);
                std::size_t plugins = 0;
                for (std::size_t f : n.files) plugins += IsPlugin(PathOf(f));
                const auto together = AskTogether(n, files);
                if (together != 0)
                {
                    // the user picks: an option for each
                    const auto isMain = [&](std::size_t f) { return IsPlugin(PathOf(f)); };
                    std::copy_if(files.begin(), files.end(), std::back_inserter(patches), isMain);
                    files.erase(std::remove_if(files.begin(), files.end(), isMain), files.end());
                }
                const bool whole = patches.empty() || (plugins == 1 && !IsTop(n));
                if (whole)
                {
                    files.insert(files.end(), patches.begin(), patches.end());
                    patches.clear();
                }

                std::set<std::size_t> taken;
                std::map<std::size_t, std::vector<std::size_t>> belongings; // of the plugins that are pieces
                if (!patches.empty())
                {
                    Owners owners;
                    for (const auto *list : {&files, &patches}) // the mod's own plugins first: they win a shared name
                        for (std::size_t f : *list)
                            if (const std::string plugin = Lower(FileName(Slashes(PathOf(f)))); IsPlugin(plugin))
                            {
                                owners.byName.emplace(plugin, f);
                                owners.byStem.emplace(Stem(plugin), f);
                            }
                    const std::set<std::size_t> split(patches.begin(), patches.end());
                    std::vector<std::size_t> rest = files;
                    for (const Node *d : content) AllFiles(*d, rest);
                    for (std::size_t r : rest)
                        if (const auto owner = owners.Of(Lower(Below(Slashes(PathOf(r)), n.path))); owner && split.count(*owner)) belongings[*owner].push_back(r);
                }
                for (std::size_t f : patches)
                {
                    const std::string path = Slashes(PathOf(f));
                    Piece p = NewPiece(path);
                    p.kind = m_patches.count(f) ? Piece::Kind::Patch : Piece::Kind::Option;
                    if (together == 2 && !m_patches.count(f)) p.choice = n.path.empty() ? "." : n.path;
                    AddFile(p, f, n.path);
                    p.items.push_back(FileItem(path, FileName(path)));
                    for (std::size_t r : belongings[f])
                    {
                        const std::string other = Slashes(PathOf(r));
                        taken.insert(r);
                        AddFile(p, r, n.path);
                        p.items.push_back(FileItem(other, Below(other, n.path)));
                    }
                    m_pieces.push_back(std::move(p));
                }

                // everything else here is one piece
                Piece p = NewPiece(n.path);
                const bool asFolder = !IsTop(n) && patches.empty() && inner.empty() && files.size() == n.files.size();
                if (asFolder) p.items.push_back(FolderItem(n.path, ""));
                for (std::size_t f : files)
                {
                    if (taken.count(f)) continue;
                    AddFile(p, f, n.path);
                    if (!asFolder) p.items.push_back(FileItem(Slashes(PathOf(f)), FileName(Slashes(PathOf(f)))));
                }
                for (const Node *d : content)
                {
                    std::vector<std::size_t> all;
                    AllFiles(*d, all);
                    const bool some = std::any_of(all.begin(), all.end(), [&](std::size_t f) { return taken.count(f) != 0; });
                    for (std::size_t f : all)
                    {
                        if (taken.count(f)) continue;
                        AddFile(p, f, n.path);
                        const std::string path = Slashes(PathOf(f));
                        if (some) p.items.push_back(FileItem(path, Below(path, n.path)));
                    }
                    if (!some && !asFolder) p.items.push_back(FolderItem(d->path, FileName(d->path)));
                }
                if (!p.installs.empty())
                {
                    if (p.title.empty()) p.title = p.plugins.empty() ? "Main files" : Stem(Slashes(PathOf(p.plugins[0])));
                    const bool patch = std::any_of(p.plugins.begin(), p.plugins.end(), [&](std::size_t f) { return m_patches.count(f) != 0; });
                    p.kind = patch || SaysPatch(FileName(p.parent)) ? Piece::Kind::Patch : IsMain(n) || IsCore(p) ? Piece::Kind::Always : Piece::Kind::Option;
                    m_pieces.push_back(std::move(p));
                }
                for (const Node *d : inner) Walk(*d);
            }

            // Several plugins in one folder, none needing another: parts of one mod, or versions of it?
            // 0 = all installed together, 1 = the user picks any, 2 = the user picks one.
            int AskTogether(const Node &n, const std::vector<std::size_t> &files)
            {
                std::vector<std::string> names;
                std::set<std::string> shapes; // without digits
                for (std::size_t f : files)
                {
                    if (!IsPlugin(PathOf(f))) continue;
                    if (m_referenced.count(f)) return 0;
                    names.push_back(FileName(Slashes(PathOf(f))));
                    std::string shape;
                    for (char c : Lower(Stem(names.back())))
                        if (c < '0' || c > '9') shape += c;
                    shapes.insert(shape);
                }
                if (names.size() < 2) return 0;
                Question q;
                q.id = "together:" + (n.path.empty() ? std::string(".") : n.path);
                q.text = std::string("These plugins are side by side in ") + (n.path.empty() ? "the mod folder" : n.path) + ": " + List(names, 8) + ". How are they used?";
                q.choices = {"All of them are installed together", "The user picks any of them", "The user picks one of them"};
                q.answer = {shapes.size() == 1 ? 2 : 0};
                q.sure = false;
                return Ask(std::move(q))[0];
            }

            static bool IsCore(const Piece &p)
            {
                const std::string folder = FileName(p.id);
                return HasWord(p.title, {"core", "main", "base", "required", "data"}) || StartsWith(folder, "00");
            }

            // "Patch - Shadowfoot Sanctum/meshes" belongs to "MyMod - Shadowfoot Sanctum patch.esp".
            void MergeExtras()
            {
                std::map<std::string, std::vector<std::size_t>> byTitle;
                for (std::size_t i = 0; i < m_pieces.size(); ++i)
                    if (m_pieces[i].kind == Piece::Kind::Patch)
                    {
                        const auto parts = Segments(m_pieces[i].title);
                        byTitle[Plain(parts.back())].push_back(i);
                        if (parts.size() > 1) byTitle[Plain(Joined(parts, 0))].push_back(i);
                    }
                std::vector<Piece> kept;
                std::vector<std::pair<std::size_t, std::size_t>> moves;
                for (std::size_t i = 0; i < m_pieces.size(); ++i)
                {
                    const Piece &p = m_pieces[i];
                    if (p.kind != Piece::Kind::Option || !p.plugins.empty()) continue;
                    const auto parts = Segments(p.title);
                    for (const std::string &key : {Plain(Joined(parts, 0)), Plain(parts.back())})
                        if (const auto it = byTitle.find(key); !key.empty() && it != byTitle.end() && it->second.size() == 1)
                        {
                            moves.emplace_back(i, it->second[0]);
                            break;
                        }
                }
                std::map<std::size_t, int> extras;
                for (const auto &[_, to] : moves) ++extras[to];
                std::set<std::size_t> gone;
                for (const auto &[from, to] : moves)
                {
                    if (extras[to] > 1) continue; // "2K/Lux" and "4K/Lux" are a choice, not parts of the Lux patch
                    const auto &has = m_pieces[to].installs;
                    if (std::any_of(m_pieces[from].installs.begin(), m_pieces[from].installs.end(), [&](const auto &i) { return has.count(i.first) != 0; })) continue;
                    gone.insert(from);
                    Piece &t = m_pieces[to];
                    t.items.insert(t.items.end(), m_pieces[from].items.begin(), m_pieces[from].items.end());
                    t.installs.insert(m_pieces[from].installs.begin(), m_pieces[from].installs.end());
                }
                for (std::size_t i = 0; i < m_pieces.size(); ++i)
                    if (!gone.count(i)) kept.push_back(std::move(m_pieces[i]));
                m_pieces = std::move(kept);
            }

            // Pieces that write the same files are alternatives.
            void FindAlternatives(bool first)
            {
                for (auto &p : m_pieces)
                {
                    p.group = -1;
                    if (p.kind == Piece::Kind::Alternative) p.kind = Piece::Kind::Option;
                }
                std::vector<std::size_t> set(m_pieces.size());
                std::iota(set.begin(), set.end(), std::size_t{0});
                const std::function<std::size_t(std::size_t)> find = [&](std::size_t i) { return set[i] == i ? i : set[i] = find(set[i]); };
                std::map<std::string, std::vector<std::size_t>> writers;
                std::map<std::string, std::size_t> choices;
                for (std::size_t i = 0; i < m_pieces.size(); ++i)
                {
                    for (const auto &[dest, _] : m_pieces[i].installs) writers[dest].push_back(i);
                    if (m_pieces[i].choice.empty() || m_pieces[i].kind == Piece::Kind::Always) continue;
                    const auto [it, fresh] = choices.emplace(m_pieces[i].choice, i);
                    if (!fresh) set[find(i)] = find(it->second);
                }
                struct Overlap
                {
                    std::size_t files = 0;
                    bool plugin = false;
                };
                std::map<std::pair<std::size_t, std::size_t>, Overlap> overlaps;
                for (const auto &[dest, list] : writers)
                    for (std::size_t x = 0; x < list.size(); ++x)
                        for (std::size_t y = x + 1; y < list.size(); ++y)
                        {
                            auto &o = overlaps[{list[x], list[y]}];
                            ++o.files;
                            o.plugin = o.plugin || (IsPlugin(dest) && DirOf(dest).empty());
                        }
                for (const auto &[pair, o] : overlaps)
                {
                    const Piece &x = m_pieces[pair.first], &y = m_pieces[pair.second];
                    // an option may replace main files; two sets of main files ("Main SE", "Main LE") are versions
                    const bool always = x.kind == Piece::Kind::Always || y.kind == Piece::Kind::Always;
                    const bool main = first && x.kind == Piece::Kind::Always && y.kind == Piece::Kind::Always && !IsTop(x) && !IsTop(y);
                    if (!main && always) continue;
                    if ((x.kind == Piece::Kind::Patch) != (y.kind == Piece::Kind::Patch)) continue;
                    if (o.plugin || o.files * (main ? 2 : 3) >= std::min(x.installs.size(), y.installs.size())) set[find(pair.first)] = find(pair.second);
                }
                std::map<std::size_t, std::vector<std::size_t>> groups;
                for (std::size_t i = 0; i < m_pieces.size(); ++i) groups[find(i)].push_back(i);
                int n = 0;
                for (const auto &[_, members] : groups)
                {
                    if (members.size() < 2) continue;
                    for (std::size_t i : members)
                    {
                        m_pieces[i].group = n;
                        if (m_pieces[i].kind != Piece::Kind::Patch) m_pieces[i].kind = Piece::Kind::Alternative;
                    }
                    ++n;
                }
            }

            void AskAlways()
            {
                std::vector<std::size_t> pieces;
                bool any = false, patches = false;
                for (std::size_t i = 0; i < m_pieces.size(); ++i)
                {
                    patches = patches || m_pieces[i].kind == Piece::Kind::Patch;
                    if (m_pieces[i].kind != Piece::Kind::Always && m_pieces[i].kind != Piece::Kind::Option) continue;
                    pieces.push_back(i);
                    any = any || m_pieces[i].kind == Piece::Kind::Always;
                }
                if (pieces.empty()) return;
                // without anything called "main", the folder with the plugin the others build on is
                if (!any)
                    for (std::size_t i : pieces)
                        if (std::any_of(m_pieces[i].plugins.begin(), m_pieces[i].plugins.end(), [&](std::size_t f) { return m_referenced.count(f) != 0; }))
                        {
                            m_pieces[i].kind = Piece::Kind::Always;
                            any = true;
                        }
                if (!any && pieces.size() == 1 && m_pieces.size() == 1)
                {
                    m_pieces[pieces[0]].kind = Piece::Kind::Always;
                    any = true;
                }
                if (pieces.size() == 1 && any && (m_pieces.size() == 1 || IsTop(m_pieces[pieces[0]]))) return; // nothing to choose from
                Question q;
                q.id = "always";
                q.text = "Which of these are always installed? The others become choices.";
                q.many = true;
                q.sure = any != patches;
                for (std::size_t k = 0; k < pieces.size(); ++k)
                {
                    const Piece &p = m_pieces[pieces[k]];
                    q.choices.push_back((p.id.empty() ? std::string("the files directly in the mod folder") : IsTop(p) ? "the files directly in " + p.id : p.id) + " (" + Files(p.installs.size()) + ")");
                    if (p.kind == Piece::Kind::Always) q.answer.push_back(static_cast<int>(k));
                }
                const auto answer = Ask(std::move(q));
                for (std::size_t k = 0; k < pieces.size(); ++k)
                    m_pieces[pieces[k]].kind =
                        std::find(answer.begin(), answer.end(), static_cast<int>(k)) != answer.end() ? Piece::Kind::Always : Piece::Kind::Option;
            }

            // ---- which mods the patches are for -------------------------------------------------------
            const std::set<std::string> &Closure(const std::string &plugin)
            {
                const auto [it, fresh] = m_closure.emplace(plugin, std::set<std::string>());
                if (!fresh) return it->second;
                std::set<std::string> all;
                if (const auto o = m_masters.other.find(plugin); o != m_masters.other.end())
                    for (const auto &m : o->second)
                    {
                        const std::string key = Lower(m);
                        if (key == plugin) continue;
                        all.insert(key);
                        const auto &more = Closure(key);
                        all.insert(more.begin(), more.end());
                    }
                return m_closure[plugin] = std::move(all);
            }

            // The masters of a piece's plugins that aren't the game's or its own.
            void ReadRaw(Piece &p)
            {
                p.raw.clear();
                std::set<std::string> own;
                for (std::size_t f : p.plugins) own.insert(Lower(FileName(Slashes(PathOf(f)))));
                for (std::size_t f : p.plugins)
                {
                    const auto *masters = MastersOf(f);
                    if (!masters) continue;
                    for (const auto &m : *masters)
                        if (const std::string key = Lower(m); !kBase.count(key) && !own.count(key)) p.raw.insert(key);
                }
            }

            // Masters most of these pieces share: at least `percent` of them, or all when there are few.
            std::set<std::string> SharedBy(const std::vector<std::size_t> &pieces, std::size_t percent = 60) const
            {
                std::map<std::string, std::size_t> count;
                std::size_t read = 0;
                for (std::size_t i : pieces)
                {
                    if (m_pieces[i].raw.empty()) continue;
                    ++read;
                    for (const auto &m : m_pieces[i].raw) ++count[m];
                }
                std::set<std::string> out;
                if (read < 2) return out;
                for (const auto &[m, n] : count)
                    if (n == read || (read > 4 && n * 100 >= read * percent)) out.insert(m);
                return out;
            }

            static std::size_t Likeness(const std::string &a, const std::string &b)
            {
                const auto x = Words(a), y = Words(b);
                std::size_t n = 0;
                for (const auto &w : x) n += std::find(y.begin(), y.end(), w) != y.end() ? w.size() : 0;
                return n;
            }

            // The shared master that is the mod the patches are for.
            std::string MainHub(const std::set<std::string> &hubs, const std::string &title, const std::vector<std::size_t> &pieces) const
            {
                std::string best;
                std::tuple<bool, std::size_t, std::size_t> score{};
                for (const auto &h : hubs)
                {
                    std::size_t n = 0;
                    for (std::size_t i : pieces) n += m_pieces[i].raw.count(h);
                    const bool plain = h != kUssep && !IsResource(h) && !IsCreationClub(h) && !m_ownNames.count(h);
                    const std::tuple<bool, std::size_t, std::size_t> s{plain, Likeness(title, Stem(h)), n};
                    if (best.empty() || s > score)
                    {
                        best = h;
                        score = s;
                    }
                }
                return best.empty() || !std::get<0>(score) ? std::string() : best;
            }

            // Splits patches by how their names start: "A - X patch", "A - Y patch", "B - X patch".
            std::vector<Target> Split(const std::vector<std::size_t> &pieces, std::size_t depth, const std::set<std::string> &above, const std::string &prefix)
            {
                std::map<std::string, std::vector<std::size_t>> buckets;
                std::map<std::string, std::string> titles;
                for (std::size_t i : pieces)
                {
                    const auto parts = Segments(m_pieces[i].title);
                    if (parts.size() < depth + 2) continue;
                    const std::string key = Plain(parts[depth]);
                    buckets[key].push_back(i);
                    titles.emplace(key, parts[depth]);
                }
                std::vector<Target> out;
                for (const auto &[key, members] : buckets)
                {
                    if (members.size() < 3) continue;
                    Target t;
                    t.prefix = prefix.empty() ? titles[key] : prefix + " - " + titles[key];
                    t.title = titles[key];
                    t.pieces = members;
                    t.hubs = SharedBy(members);
                    std::set<std::string> fresh;
                    for (const auto &h : t.hubs)
                        if (!above.count(h)) fresh.insert(h);
                    const std::string hub = MainHub(fresh, t.title, members);
                    if (hub.empty() && (depth > 0 || !t.hubs.empty())) continue; // a kind of patch, not a mod being patched
                    t.plugin = hub;
                    auto deeper = Split(members, depth + 1, t.hubs, t.prefix);
                    std::size_t covered = 0;
                    for (const auto &d : deeper) covered += d.pieces.size();
                    if (deeper.size() >= 2 && covered * 5 >= members.size() * 3)
                        out.insert(out.end(), std::make_move_iterator(deeper.begin()), std::make_move_iterator(deeper.end()));
                    else
                        out.push_back(std::move(t));
                }
                return out;
            }

            // The same by the folder they are in: "CACO/X.esp", "CACO/Y/Y.esp", "WACCF/X.esp".
            std::vector<Target> SplitByFolder(const std::vector<std::size_t> &pieces)
            {
                std::map<std::string, std::vector<std::size_t>> buckets;
                for (std::size_t i : pieces)
                {
                    const std::string id = OutsideFomod(m_pieces[i].id);
                    if (const auto p = id.find('/'); p != std::string::npos) buckets[id.substr(0, p)].push_back(i);
                }
                std::vector<Target> out;
                for (const auto &[folder, members] : buckets)
                {
                    if (members.size() < 3) continue;
                    Target t;
                    t.hubs = SharedBy(members);
                    t.plugin = MainHub(t.hubs, folder, members);
                    if (t.plugin.empty()) continue;
                    t.pieces = members;
                    t.title = folder.size() > 6 ? WithoutNumber(folder) : Stem(NameOf(t.plugin)); // a folder is often only an abbreviation
                    if (std::any_of(out.begin(), out.end(), [&](const Target &o) { return o.title == t.title; })) t.title = folder;
                    out.push_back(std::move(t));
                }
                return out;
            }

            // The shared masters that mean something to the user, for the page's own condition.
            void SetPageNeeds(Target &t)
            {
                t.needs.clear();
                if (t.plugin.empty()) return;
                std::set<std::string> need = t.hubs, implied;
                Drop(need, [&](const std::string &m) { return m_ownNames.count(m) != 0 || m == kUssep || IsResource(m) || IsCreationClub(m); }, true);
                for (const auto &m : need) implied.insert(Closure(m).begin(), Closure(m).end());
                Drop(need, [&](const std::string &m) { return implied.count(m) != 0; });
                need.insert(t.plugin);
                for (const auto &m : need) t.needs.push_back(NameOf(m));
            }

            void PlanPages()
            {
                std::vector<std::size_t> patches;
                for (std::size_t i = 0; i < m_pieces.size(); ++i)
                {
                    ReadRaw(m_pieces[i]);
                    if (m_pieces[i].kind == Piece::Kind::Patch) patches.push_back(i);
                }
                if (patches.empty()) return;
                auto targets = Split(patches, 0, {}, "");
                const auto covered = [](const std::vector<Target> &list) {
                    std::size_t n = 0;
                    for (const auto &t : list) n += t.pieces.size();
                    return n;
                };
                if (auto folders = SplitByFolder(patches); folders.size() >= 2 && (targets.size() < 2 || covered(folders) * 2 > covered(targets) * 3))
                    targets = std::move(folders);
                std::stable_sort(targets.begin(), targets.end(), [](const Target &a, const Target &b) { return a.pieces.size() > b.pieces.size(); });
                // a page's title also names its flag
                std::map<std::string, int> titles;
                for (const auto &x : targets) ++titles[Lower(x.title)];
                for (auto &x : targets)
                    if (titles[Lower(x.title)] > 1 && !x.prefix.empty()) x.title = x.prefix;
                std::set<std::string> used;
                for (auto &x : targets)
                {
                    const std::string title = x.title;
                    for (int n = 2; !used.insert(Lower(x.title)).second; ++n) x.title = title + " " + std::to_string(n);
                }
                std::vector<int> chosen;
                if (targets.size() >= 2)
                {
                    Question q;
                    q.id = "pages";
                    q.text = "Which of these mods get a page of their own? Their patches are shown only to users who say they have the mod.";
                    q.many = true;
                    for (std::size_t i = 0; i < targets.size(); ++i)
                    {
                        q.choices.push_back(targets[i].title + " (" + (targets[i].plugin.empty() ? "" : NameOf(targets[i].plugin) + ", ") +
                                            std::to_string(targets[i].pieces.size()) + " patches)");
                        // a page for a handful of patches is more clicking than choosing
                        if (targets[i].pieces.size() >= 6) q.answer.push_back(static_cast<int>(i));
                    }
                    if (q.answer.size() == 1 && targets[0].pieces.size() * 2 < patches.size()) q.answer.clear();
                    q.sure = q.answer.size() != 1;
                    chosen = Ask(std::move(q));
                }
                std::set<std::size_t> left(patches.begin(), patches.end());
                for (int c : chosen)
                {
                    for (std::size_t i : targets[static_cast<std::size_t>(c)].pieces)
                    {
                        m_pieces[i].page = static_cast<int>(m_targets.size());
                        left.erase(i);
                    }
                    m_targets.push_back(std::move(targets[static_cast<std::size_t>(c)]));
                }
                for (std::size_t i = 0; i < targets.size(); ++i)
                    if (std::find(chosen.begin(), chosen.end(), static_cast<int>(i)) == chosen.end())
                        for (std::size_t x : targets[i].pieces) m_pieces[x].section = targets[i].title;
                // the rest share a page
                Target rest;
                rest.pieces.assign(left.begin(), left.end());
                rest.hubs = SharedBy(rest.pieces, m_targets.empty() ? 60 : 90);
                // the names that most of them start with: the mod they're for
                std::map<std::string, std::pair<std::size_t, std::string>> starts;
                for (std::size_t i : rest.pieces)
                {
                    const auto parts = Segments(m_pieces[i].title);
                    if (parts.size() < 2) continue;
                    auto &s = starts[Plain(parts[0])];
                    ++s.first;
                    s.second = parts[0];
                }
                for (const auto &[_, s] : starts)
                    if (s.first * 2 > rest.pieces.size()) rest.prefix = s.second;
                rest.plugin = MainHub(rest.hubs, rest.prefix.empty() ? m_name : rest.prefix, rest.pieces);
                if (!rest.pieces.empty())
                {
                    for (std::size_t i : rest.pieces) m_pieces[i].page = static_cast<int>(m_targets.size());
                    m_targets.push_back(std::move(rest));
                }
                for (auto &t : m_targets)
                {
                    SetPageNeeds(t);
                    t.common = SharedBy(t.pieces, 90);
                }
            }

            std::string NameOf(const std::string &plugin) const
            {
                if (const auto it = m_names.find(plugin); it != m_names.end()) return it->second;
                for (const auto &[_, masters] : m_masters.other)
                    for (const auto &m : masters)
                        if (Lower(m) == plugin) return m;
                return plugin;
            }

            // Which of the masters say that the user wants this patch.
            void FindNeeds()
            {
                std::map<std::string, std::size_t> patchOf; // this mod's choices by plugin name, when only one has it
                for (std::size_t i = 0; i < m_pieces.size(); ++i)
                    if (m_pieces[i].kind != Piece::Kind::Always)
                        for (std::size_t f : m_pieces[i].plugins)
                        {
                            const auto [it, fresh] = patchOf.emplace(Lower(FileName(Slashes(PathOf(f)))), i);
                            if (!fresh) it->second = m_pieces.size();
                        }
                std::set<std::string> always;
                for (const auto &p : m_pieces)
                    if (p.kind == Piece::Kind::Always)
                        for (std::size_t f : p.plugins) always.insert(Lower(FileName(Slashes(PathOf(f)))));
                struct Found
                {
                    std::set<std::string> need;
                    bool sure = false;
                };
                std::map<std::size_t, Found> found;
                std::map<std::string, std::set<std::set<std::string>>> byTitle; // what patches with this name are for
                std::vector<std::pair<std::size_t, std::size_t>> brings;         // piece -> a patch that comes with it

                for (std::size_t i = 0; i < m_pieces.size(); ++i)
                {
                    Piece &p = m_pieces[i];
                    if (p.kind != Piece::Kind::Patch) continue;
                    const Target &target = m_targets[static_cast<std::size_t>(p.page)];
                    std::set<std::string> need = p.raw, own, implied;
                    const auto imply = [&](const std::string &m) {
                        const auto &all = Closure(m);
                        implied.insert(all.begin(), all.end());
                    };
                    // the mod's own plugins that are there anyway, with all they need
                    std::vector<std::string> given;
                    for (const auto &m : p.raw)
                        if (always.count(m)) given.push_back(m);
                    while (!given.empty())
                    {
                        const std::string m = given.back();
                        given.pop_back();
                        if (!own.insert(m).second) continue;
                        need.erase(m);
                        for (const auto &next : MastersByName(m))
                        {
                            if (kBase.count(next)) continue;
                            implied.insert(next);
                            imply(next);
                            if (m_ownNames.count(next)) given.push_back(next);
                        }
                    }
                    // a patch on a patch needs what that patch needs
                    for (;;)
                    {
                        std::vector<std::string> expand;
                        for (const auto &m : need)
                            if (!own.count(m) && m_ownNames.count(m)) expand.push_back(m);
                        if (expand.empty()) break;
                        for (const auto &m : expand)
                        {
                            need.erase(m);
                            own.insert(m);
                            if (const auto it = patchOf.find(m); it != patchOf.end() && it->second < m_pieces.size() && it->second != i)
                            {
                                const Piece &other = m_pieces[it->second];
                                if (other.kind != Piece::Kind::Patch)
                                    p.after.push_back(it->second);
                                else if (target.hubs.count(m) && other.group < 0)
                                    brings.emplace_back(i, it->second); // what most patches here build on
                                else
                                    p.builds.push_back(it->second);
                            }
                            for (const auto &next : MastersByName(m))
                                if (!kBase.count(next) && !own.count(next)) need.insert(next);
                        }
                    }
                    for (const auto &m : own) need.erase(m);
                    // what other masters bring along, and what the user said by choosing the page
                    for (const auto &m : need) imply(m);
                    if (m_targets.size() > 1 && !target.title.empty())
                        for (const auto &n : target.needs)
                        {
                            implied.insert(Lower(n));
                            imply(Lower(n));
                        }
                    Drop(need, [&](const std::string &m) { return implied.count(m) != 0; }, true);

                    // what tells this patch from the others: without that there's nothing to detect
                    const auto common = [&](const std::string &m) { return target.common.count(m) != 0 || m == target.plugin; };
                    if (std::all_of(need.begin(), need.end(), common))
                    {
                        std::set<std::string> rest = p.raw;
                        Drop(rest, [&](const std::string &m) { return m_ownNames.count(m) != 0 || common(m); }, true);
                        if (rest.empty()) need.clear();
                        else
                        {
                            rest = Meaning(rest, Titled(p));
                            need.insert(rest.begin(), rest.end());
                        }
                    }

                    const auto meaning = Meaning(need, Titled(p), &target);
                    bool unread = false;
                    for (const auto &m : meaning) unread = unread || !m_masters.other.count(m);
                    if (!need.empty()) byTitle[Plain(Titled(p))].insert(meaning);
                    found[i] = {need, !need.empty() && (meaning.size() == 1 || !unread) && meaning.size() < 4};
                }
                for (const auto &[i, other] : brings)
                    for (const auto &item : m_pieces[other].items)
                        if (auto &items = m_pieces[i].items; std::find(items.begin(), items.end(), item) == items.end()) items.push_back(item);
                for (auto &p : m_pieces)
                {
                    std::sort(p.after.begin(), p.after.end());
                    p.after.erase(std::unique(p.after.begin(), p.after.end()), p.after.end());
                    for (std::size_t a : p.after) m_pieces[a].remembered = true;
                }
                for (auto &[i, f] : found)
                {
                    Piece &p = m_pieces[i];
                    const Target &target = m_targets[static_cast<std::size_t>(p.page)];
                    std::set<std::string> &need = f.need;
                    // nothing to go by: what are the patches with the same name on other pages for?
                    if (need.empty())
                        if (const auto it = byTitle.find(Plain(Titled(p))); it != byTitle.end() && it->second.size() == 1) need = *it->second.begin();

                    std::vector<std::string> choices(p.raw.begin(), p.raw.end());
                    for (const auto &m : need)
                        if (!p.raw.count(m)) choices.push_back(m);
                    choices.erase(std::remove_if(choices.begin(), choices.end(), [&](const std::string &m) { return m_ownNames.count(m) != 0; }), choices.end());
                    if (choices.empty()) continue;
                    Question q;
                    q.id = "when:" + p.id;
                    q.text = "Which mods is " + Quote(Titled(p)) + " for? It is selected at the start when all of them are active, and can always be chosen.";
                    q.many = true;
                    for (std::size_t k = 0; k < choices.size(); ++k)
                    {
                        q.choices.push_back(NameOf(choices[k]));
                        if (!need.count(choices[k])) continue;
                        q.answer.push_back(static_cast<int>(k));
                    }
                    q.sure = f.sure;
                    std::set<std::string> tests;
                    for (int a : Ask(std::move(q)))
                    {
                        tests.insert(choices[static_cast<std::size_t>(a)]);
                        p.tests.push_back(NameOf(choices[static_cast<std::size_t>(a)]));
                    }
                    for (const auto &m : Meaning(tests, Titled(p), &target)) p.needs.push_back(NameOf(m));
                }
            }

            // The masters a person would name when asked what the patch is for: not the plugins nearly
            // everybody has or that only hold resources, unless there is nothing else or the title says so.
            std::set<std::string> Meaning(std::set<std::string> tests, const std::string &title, const Target *page = nullptr) const
            {
                if (page) Drop(tests, [&](const std::string &m) { return page->common.count(m) != 0 || m == page->plugin; });
                const std::set<std::string> all = tests;
                Drop(tests, [](const std::string &m) { return IsFreeContent(m); });
                Drop(tests, [](const std::string &m) { return IsResource(m); });
                Drop(tests, [](const std::string &m) { return m == kUssep; });
                Drop(tests, [](const std::string &m) { return IsCreationClub(m); });
                for (const auto &m : all)
                    if (IsNamedAfter(title, m)) tests.insert(m);
                return tests;
            }

            template <class F>
            static void Drop(std::set<std::string> &from, F unwanted, bool evenLast = false)
            {
                std::set<std::string> left;
                for (const auto &m : from)
                    if (!unwanted(m)) left.insert(m);
                if (evenLast || !left.empty()) from = std::move(left);
            }

            std::set<std::string> MastersByName(const std::string &plugin) const
            {
                if (const auto it = m_mastersByName.find(plugin); it != m_mastersByName.end()) return it->second;
                std::set<std::string> out;
                if (const auto it = m_masters.other.find(plugin); it != m_masters.other.end())
                    for (const auto &m : it->second) out.insert(Lower(m));
                return out;
            }

            // Is the title this plugin's name, or a usual short form of it?
            static bool IsNamedAfter(const std::string &title, const std::string &plugin)
            {
                if (plugin == kUssep) return HasWord(title, {"ussep"}) || title.find("Unofficial Skyrim") != std::string::npos;
                const std::string t = Plain(title), p = Plain(Stem(plugin));
                return t.size() >= 4 && (t == p || (t.size() >= 6 && p.size() >= 6 && (StartsWith(p, t) || StartsWith(t, p))));
            }

            // ---- the installer ---------------------------------------------------------------------------
            // What the option is called: the name without what its page already says.
            std::string Titled(const Piece &p) const
            {
                if (p.kind != Piece::Kind::Patch) return p.title;
                const auto parts = Segments(p.title);
                std::size_t from = 0;
                if (p.page >= 0)
                {
                    const std::string &shared = m_targets[static_cast<std::size_t>(p.page)].prefix;
                    const auto prefix = Segments(p.section.empty() ? shared : p.section);
                    while (from < prefix.size() && from + 1 < parts.size() && Plain(parts[from]) == Plain(prefix[from])) ++from;
                }
                std::string title = Joined(parts, from);
                if (StartsWith(title, "CC ") && !p.needs.empty()) title = title.substr(3);
                return title;
            }

            static json Active(const std::string &plugin) { return json{{"plugin", plugin}, {"state", "Active"}}; }

            static json All(std::vector<json> conditions)
            {
                if (conditions.size() == 1) return conditions[0];
                return json{{"all", conditions}};
            }

            // The flag that says a piece was chosen. Its title, unless another piece has the same.
            std::string FlagOf(const Piece &p) const
            {
                const std::string title = Lower(p.title);
                const auto same = std::count_if(m_pieces.begin(), m_pieces.end(), [&](const Piece &x) { return Lower(x.title) == title; });
                return same > 1 ? p.id : p.title;
            }

            json Chosen(std::size_t piece) const { return json{{"flag", FlagOf(m_pieces[piece])}, {"value", "On"}}; }

            json Option(const Piece &p, const std::vector<std::string> &unless = {}) const
            {
                json o = json::object();
                o["name"] = Titled(p);
                if (!p.tests.empty() || !p.after.empty())
                {
                    std::vector<json> when;
                    for (std::size_t a : p.after) when.push_back(Chosen(a));
                    for (const auto &n : p.tests) when.push_back(Active(n));
                    for (const auto &n : unless) when.push_back(json{{"plugin", n}, {"state", "Missing"}});
                    o["type"] = json{{"default", "Optional"}, {"patterns", json::array({json{{"when", All(when)}, {"type", "Recommended"}}})}};
                    std::vector<std::string> names = p.needs;
                    for (std::size_t a : p.after) names.push_back(Quote(m_pieces[a].title));
                    o["description"] = "For use with " + List(names, 10) + ". Selected for you when " +
                                       (when.size() == 1 && p.after.empty() ? "it is active." : "everything it needs is there.");
                }
                else
                    o["description"] = p.kind == Piece::Kind::Patch ? "Choose this if you use the mod it is for; it can't be detected." : "";
                o["files"] = p.items;
                if (p.remembered) o["flags"] = json::array({json{{"name", FlagOf(p)}, {"value", "On"}}});
                return o;
            }

            // Options of one group must not share a name: presets and saved choices go by it.
            void TellApart(const std::vector<std::size_t> &pieces, json &options) const
            {
                const auto key = [&](std::size_t k) { return Lower(options[k]["name"].get<std::string>()); };
                std::map<std::string, std::vector<std::size_t>> same;
                for (std::size_t k = 0; k < options.size(); ++k) same[key(k)].push_back(k);
                for (const auto &[_, twins] : same)
                {
                    if (twins.size() < 2) continue;
                    // by folder when the folders differ, else by plugin, else by number
                    std::vector<std::vector<std::string>> ways(3);
                    for (std::size_t n = 0; n < twins.size(); ++n)
                    {
                        const Piece &p = m_pieces[pieces[twins[n]]];
                        ways[0].push_back(WithoutNumber(FileName(DirOf(p.id))));
                        ways[1].push_back(p.plugins.empty() ? FileName(p.id) : Stem(Slashes(PathOf(p.plugins[0]))));
                        ways[2].push_back(std::to_string(n + 1));
                    }
                    for (const auto &way : ways)
                    {
                        std::set<std::string> distinct;
                        for (const auto &w : way) distinct.insert(Lower(w));
                        if (distinct.size() < twins.size()) continue;
                        for (std::size_t n = 0; n < twins.size(); ++n)
                            if (!way[n].empty()) options[twins[n]]["name"] = options[twins[n]]["name"].get<std::string>() + " (" + way[n] + ")";
                        break;
                    }
                }
            }

            // The same for the groups of a page: the second "Plugin type" says what it is for.
            static void NameOnce(json &groups)
            {
                std::set<std::string> used;
                for (auto &g : groups)
                {
                    std::string name = g["name"].get<std::string>();
                    if (used.count(Lower(name))) name += ": " + g["options"][0]["name"].get<std::string>();
                    for (int n = 2; used.count(Lower(name)); ++n) name = g["name"].get<std::string>() + " " + std::to_string(n);
                    used.insert(Lower(name));
                    g["name"] = name;
                }
            }

            json Options(const std::vector<std::size_t> &pieces) const
            {
                json options = json::array();
                for (std::size_t i : pieces) options.push_back(Option(m_pieces[i]));
                TellApart(pieces, options);
                return options;
            }

            static json Group(const std::string &name, const char *type, json options)
            {
                return json{{"name", name}, {"type", type}, {"options", std::move(options)}};
            }

            static json Step(const std::string &name, json groups) { return json{{"name", name}, {"groups", std::move(groups)}}; }

            std::vector<std::size_t> Sorted(std::vector<std::size_t> pieces) const
            {
                std::sort(pieces.begin(), pieces.end(), [&](std::size_t a, std::size_t b) {
                    const std::string x = Titled(m_pieces[a]), y = Titled(m_pieces[b]);
                    return x == y ? m_pieces[a].id < m_pieces[b].id : LessName(x, y);
                });
                return pieces;
            }

            // A heading for alternatives.
            std::string GroupName(const std::vector<std::size_t> &pieces) const
            {
                const auto all = [&](std::initializer_list<const char *> words) {
                    return std::all_of(pieces.begin(), pieces.end(), [&](std::size_t i) {
                        const std::string &id = m_pieces[i].id;
                        return HasWord(IsPlugin(id) ? id.substr(0, id.size() - 4) : id, words);
                    });
                };
                if (all({"512", "1k", "2k", "4k", "8k", "1024", "2048", "4096", "8192"})) return "Texture size";
                if (all({"cbbe", "3ba", "3bbb", "bhunp", "unp", "unpb", "uunp", "vanilla", "himbo", "sos", "tng"})) return "Body";
                if (all({"se", "sse", "ae", "le", "vr", "gog"})) return "Game version";
                if (all({"esp", "esl", "espfe", "esm"})) return "Plugin type";
                // the words they have in common
                std::vector<std::string> common = Words(Titled(m_pieces[pieces[0]]));
                for (std::size_t i : pieces)
                {
                    const auto words = Words(Titled(m_pieces[i]));
                    common.erase(std::remove_if(common.begin(), common.end(), [&](const std::string &w) { return std::find(words.begin(), words.end(), w) == words.end(); }),
                                 common.end());
                }
                // as the first one writes them
                std::string name, token;
                for (char c : Titled(m_pieces[pieces[0]]) + " ")
                {
                    if (c != ' ')
                    {
                        token += c;
                        continue;
                    }
                    const auto words = Words(token);
                    if (!words.empty() && std::all_of(words.begin(), words.end(), [&](const std::string &w) { return std::find(common.begin(), common.end(), w) != common.end(); }))
                        name += (name.empty() ? "" : " ") + Trimmed(token);
                    token.clear();
                }
                const std::string parent = m_pieces[pieces[0]].parent;
                if (name.empty() && !parent.empty()) name = WithoutNumber(FileName(parent));
                return name.empty() ? "Choose a version" : Cap(name);
            }

            // Alternatives: one group; the type is a question.
            json AlternativeGroup(const std::vector<std::size_t> &pieces, bool patches)
            {
                json options = json::array();
                for (std::size_t i : pieces)
                {
                    // the smaller of "Lux" and "Lux + SFCO" is for those who don't have the rest
                    std::vector<std::string> unless;
                    for (std::size_t j : pieces)
                    {
                        const auto &mine = m_pieces[i].needs, &theirs = m_pieces[j].needs;
                        if (mine.empty() || theirs.size() != mine.size() + 1) continue;
                        std::vector<std::string> more;
                        for (const auto &n : theirs)
                            if (std::find(mine.begin(), mine.end(), n) == mine.end()) more.push_back(n);
                        if (more.size() == 1 && std::find(unless.begin(), unless.end(), more[0]) == unless.end()) unless.push_back(more[0]);
                    }
                    options.push_back(Option(m_pieces[i], unless));
                }
                TellApart(pieces, options);
                const std::string name = GroupName(pieces);
                Question q;
                q.id = "choose:" + m_pieces[pieces[0]].id;
                std::vector<std::string> names;
                for (std::size_t i : pieces) names.push_back(Quote(Titled(m_pieces[i])));
                q.text = List(names, 8) + (m_pieces[pieces[0]].choice.empty() ? " install the same files, so at most one of them can be used." : " are versions of each other.") +
                         " Does the user have to choose one?";
                q.choices = {"Yes, exactly one", "No, one or none"};
                bool optional = patches;
                for (std::size_t i : pieces) optional = optional || HasWord(m_pieces[i].id, {"optional", "optionals", "extra", "extras", "addon", "addons"});
                q.answer = {optional ? 1 : 0};
                const auto answer = Ask(std::move(q));
                return Group(name, answer[0] == 0 ? "SelectExactlyOne" : "SelectAtMostOne", std::move(options));
            }

            // Groups for some patches: the Creation Club, single patches, alternatives, undetectable ones.
            json PatchGroups(const std::vector<std::size_t> &pieces)
            {
                json groups = json::array();
                std::vector<std::size_t> cc, other, byHand;
                std::map<std::string, std::vector<std::size_t>> sections;
                std::map<int, std::vector<std::size_t>> alternatives;
                for (std::size_t i : Sorted(pieces))
                {
                    const Piece &p = m_pieces[i];
                    if (p.group >= 0)
                    {
                        alternatives[p.group].push_back(i);
                        continue;
                    }
                    if (!p.section.empty())
                    {
                        sections[p.section].push_back(i);
                        continue;
                    }
                    const bool club = !p.needs.empty() && std::all_of(p.needs.begin(), p.needs.end(), [](const std::string &n) { return IsCreationClub(Lower(n)); });
                    (p.needs.empty() ? byHand : club ? cc : other).push_back(i);
                }
                if (!cc.empty()) groups.push_back(Group("Creation Club", "SelectAny", Options(cc)));
                if (!other.empty()) groups.push_back(Group(groups.empty() ? "Patches" : "Other mods", "SelectAny", Options(other)));
                for (const auto &[name, members] : sections) groups.push_back(Group(name, "SelectAny", Options(members)));
                for (const auto &[_, members] : alternatives)
                    if (members.size() > 1) groups.push_back(AlternativeGroup(members, true));
                    else
                    {
                        json options = json::array({Option(m_pieces[members[0]])}); // its alternatives are on another page
                        groups.push_back(Group(Titled(m_pieces[members[0]]), "SelectAny", std::move(options)));
                    }
                if (!byHand.empty()) groups.push_back(Group("Choose these yourself", "SelectAny", Options(byHand)));
                NameOnce(groups);
                return groups;
            }

            void Write()
            {
                json p = project::NewProject(m_name);
                json steps = json::array(), conditional = json::array();

                // a choice that replaces files that are always there has to win over them
                std::set<std::string> fixed;
                for (const auto &x : m_pieces)
                    if (x.kind == Piece::Kind::Always)
                        for (const auto &[dest, _] : x.installs) fixed.insert(dest);
                for (auto &x : m_pieces)
                    if (x.kind != Piece::Kind::Always && std::any_of(x.installs.begin(), x.installs.end(), [&](const auto &i) { return fixed.count(i.first) != 0; }))
                        for (auto &item : x.items) item["priority"] = 1;

                // always installed
                std::vector<std::size_t> options;
                std::map<int, std::vector<std::size_t>> alternatives;
                for (std::size_t i = 0; i < m_pieces.size(); ++i)
                {
                    const Piece &x = m_pieces[i];
                    if (x.kind == Piece::Kind::Always)
                        for (const auto &item : x.items) p["requiredFiles"].push_back(item);
                    else if (x.kind == Piece::Kind::Option) options.push_back(i);
                    else if (x.kind == Piece::Kind::Alternative) alternatives[x.group].push_back(i);
                }

                // the mod's own choices
                json own = json::array();
                for (const auto &[_, members] : alternatives) own.push_back(AlternativeGroup(Sorted(members), false));
                if (!options.empty())
                {
                    own.push_back(Group("Options", "SelectAny", Options(Sorted(options))));
                }
                NameOnce(own);
                if (!own.empty()) steps.push_back(Step("Options", std::move(own)));

                WritePatches(steps, conditional);
                p["steps"] = std::move(steps);
                if (!conditional.empty()) p["conditionalFiles"] = std::move(conditional);
                m_result.project = std::move(p);
                if (!m_unplaced.empty())
                    m_result.notes.push_back("not installed, because it isn't clear where in Data they go: " + List(m_unplaced, 10));
            }

            void WritePatches(json &steps, json &conditional)
            {
                if (m_targets.empty()) return;
                // patches that combine others of the mod: "A + B", on top of the patches for A and for B
                std::vector<std::size_t> combined;
                for (std::size_t i = 0; i < m_pieces.size(); ++i)
                {
                    auto &b = m_pieces[i].builds;
                    std::sort(b.begin(), b.end());
                    b.erase(std::unique(b.begin(), b.end()), b.end());
                    if (m_pieces[i].kind == Piece::Kind::Patch && !b.empty() && m_pieces[i].group < 0) combined.push_back(i);
                }
                if (!combined.empty())
                {
                    Question q;
                    q.id = "combined";
                    std::vector<std::string> names;
                    for (std::size_t i : Sorted(combined)) names.push_back(Quote(m_pieces[i].title));
                    q.text = std::to_string(combined.size()) + (combined.size() == 1 ? " patch builds" : " patches build") + " on other patches of this mod (" + List(names, 5) +
                             "). How are they installed?";
                    q.choices = {"Automatically, when the patches they build on are chosen", "As choices, with the other patches"};
                    q.answer = {0};
                    if (Ask(std::move(q))[0] == 1) combined.clear();
                }
                std::set<std::size_t> automatic(combined.begin(), combined.end());
                // one built on another automatic one depends on the choices below that (FindNeeds lists them
                // all); with no choice below it (patches that need each other) it has to be one itself
                for (bool again = true; again;)
                {
                    again = false;
                    for (std::size_t i : combined)
                    {
                        const auto &b = m_pieces[i].builds;
                        if (automatic.count(i) && std::all_of(b.begin(), b.end(), [&](std::size_t x) { return automatic.count(x) != 0; }))
                        {
                            automatic.erase(i);
                            again = true;
                        }
                    }
                }
                combined.assign(automatic.begin(), automatic.end());
                for (std::size_t i : combined)
                {
                    auto &b = m_pieces[i].builds;
                    b.erase(std::remove_if(b.begin(), b.end(), [&](std::size_t x) { return automatic.count(x) != 0; }), b.end());
                    for (std::size_t x : b) m_pieces[x].remembered = true;
                }

                const bool pages = m_targets.size() > 1;
                if (pages)
                {
                    json mods = json::array();
                    for (const auto &t : m_targets)
                    {
                        if (t.title.empty()) continue;
                        json o{{"name", t.title}};
                        if (!t.needs.empty())
                        {
                            std::vector<json> when;
                            for (const auto &n : t.needs) when.push_back(Active(n));
                            o["type"] = json{{"default", "Optional"}, {"patterns", json::array({json{{"when", All(when)}, {"type", "Recommended"}}})}};
                        }
                        o["description"] = "Shows the patches for " + t.title + ".";
                        o["flags"] = json::array({json{{"name", "page: " + t.title}, {"value", "On"}}});
                        mods.push_back(std::move(o));
                    }
                    steps.push_back(Step("Your mods", json::array({Group("Which of these do you use?", "SelectAny", std::move(mods))})));
                }
                for (const auto &t : m_targets)
                {
                    std::vector<std::size_t> shown;
                    for (std::size_t i : t.pieces)
                        if (!automatic.count(i)) shown.push_back(i);
                    if (shown.empty()) continue;
                    json step = Step(t.title.empty() ? (pages ? "Other patches" : "Patches") : t.title, PatchGroups(shown));
                    if (pages && !t.title.empty()) step["visible"] = json{{"flag", "page: " + t.title}, {"value", "On"}};
                    steps.push_back(std::move(step));
                }
                for (std::size_t i : combined)
                {
                    const Piece &x = m_pieces[i];
                    std::vector<json> when;
                    std::set<std::string> covered;
                    for (std::size_t a : x.after) when.push_back(Chosen(a));
                    for (std::size_t b : x.builds)
                    {
                        when.push_back(Chosen(b));
                        for (const auto &n : m_pieces[b].tests)
                        {
                            const auto &more = Closure(Lower(n));
                            covered.insert(Lower(n));
                            covered.insert(more.begin(), more.end());
                        }
                    }
                    for (const auto &n : x.tests)
                        if (!covered.count(Lower(n))) when.push_back(Active(n));
                    conditional.push_back(json{{"when", All(when)}, {"files", x.items}});
                }
            }
        };
    }

    Result Infer(const std::string &name, const std::vector<analysis::ModFile> &files, const Masters &masters, const Answers &answers)
    {
        return Builder(name, files, masters, answers).Run();
    }

    std::vector<std::string> OutsideMasters(const std::vector<analysis::ModFile> &files, const Masters &masters)
    {
        std::set<std::string> own, out;
        for (const auto &f : files)
            if (IsPlugin(f.path)) own.insert(Lower(FileName(Slashes(f.path))));
        for (const auto *map : {&masters.own, &masters.other})
            for (const auto &[_, list] : *map)
                for (const auto &m : list)
                    if (const std::string key = Lower(m); !kBase.count(key) && !own.count(key)) out.insert(key);
        return {out.begin(), out.end()};
    }
}
