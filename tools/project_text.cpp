// The help text (the complete reference, written so an LLM agent can work from it alone) and the
// JSON Schema of fomod.json. Split into pieces: MSVC limits one string literal to 16 KB.
#include "project.hpp"

namespace fomod::project
{
    const char *HelpText()
    {
        static const std::string text = std::string(
R"HELP(fomod-tool: create, edit, check and format FOMOD installers: the XmlScript installers
(fomod/ModuleConfig.xml) that Vortex, Mod Organizer 2 and other mod managers run.

This help is the complete reference. It is written so that an AI agent can create or edit a
FOMOD from it alone. You edit a JSON project file (fomod.json, described under PROJECT FILE
below: read that section before writing one); fomod-tool turns it into fomod/ModuleConfig.xml
and fomod/info.xml and checks the result the way the installer reads it.

COMMANDS

  fomod-tool new <mod folder> [--name <text>] [--force]
      Writes <mod folder>/fomod/fomod.json, a starting project named after the folder (or
      --name), keeping what an existing fomod/info.xml says. Refuses if fomod.json exists, or
      if the mod already has a ModuleConfig.xml (use export-json for that), unless --force.

  fomod-tool new <mod folder> --infer [--answer <question>=<numbers>]... [--answers <file>]
                 [--data <folder>]... [--skqe <file>] [--masters <file>] [--ask] [--dry-run]
                 [--json] [--all] [--name <text>] [--force]
      The same, but works out the installer from the mod's files: what is always installed,
      which folders are versions of one another, and which plugins are patches for which mods
      (Recommended when all their masters are active, else Optional). Start here: it is
      usually most of the work. It then lists the guesses worth confirming, as numbered
      questions. Put those to the mod's author in plain words; don't answer for them unless the
      files make it obvious. Then run it again with --force and every answer so far, e.g.
      --answer "pages=1,3" --answer "always=none", or edit fomod.json instead.
      --answers <file>: a JSON file {"<question>": [numbers], ...}.
      --data <folder>: where the plugins the patches need are: the game's Data folder, or a mod
      manager's folder of mods. The guesses about patches are clearly better with it.
      Masters are read with skqe (Skyrim Query Engine), found next to fomod-tool, on PATH or at
      --skqe. Without it, --masters <file> can say them: {"<plugin>": ["Skyrim.esm", ...], ...}.
      With neither, patches are recognised by name only and can't be matched to their mods.
      --dry-run prints the project instead of writing it. --json gives {"written", "file",
      "notes", "questions": [{"id", "text", "choices", "many", "answer", "answered", "sure"}]},
      plus "project" with --dry-run; numbers count from 1. --all lists the sure guesses too.
      --ask puts the questions at a console, for people; agents can't use it.

  fomod-tool export-json <archive|mod folder|ModuleConfig.xml> [--write | --out <file>] [--force]
      Reads an existing FOMOD (any XmlScript version, 1.0 to 5.0) and prints the equivalent
      project to stdout. --write saves it as fomod.json next to the ModuleConfig.xml (for a
      mod folder or a ModuleConfig.xml, not an archive); --out saves it anywhere. Existing files are only
      replaced with --force. Notes (what was converted, dropped or looks wrong) go to stderr,
      or to stdout when the project is written to a file. XML comments are not kept.

  fomod-tool build <mod folder|fomod.json> [--mod <folder>] [--dry-run] [--force] [--json]
                   [--all] [--strict] [--no-lint] [--stop-patterns <file>]
      Checks fomod.json, writes <mod>/fomod/ModuleConfig.xml (XmlScript 5.0, UTF-8) and, when
      the project has "info", <mod>/fomod/info.xml, then runs `check` on the result. Given a
      folder, the project is <folder>/fomod/fomod.json. Given a file, the mod folder is
      --mod, else the folder holding the file's "fomod" folder, else the file's folder.
      Nothing is written if fomod.json has errors. Files fomod-tool wrote are replaced freely;
      a ModuleConfig.xml or info.xml it didn't write is only replaced with --force
      (export-json it first so nothing is lost).
      --dry-run checks without writing. --json prints one JSON object:
      {"written": bool, "files": [...], "projectErrors": [{"where", "message"}], "check": <check --json report or null>}.

  fomod-tool check <mod folder|archive|fomod.json> [--json] [--all] [--strict] [--no-lint]
                   [--stop-patterns <file>]
      Everything `validate` checks, plus what the installer will actually do with the mod's
      files: files it never installs, conditions that can never hold (and what that blocks),
      files that overwrite each other by accident, options that do nothing or can't be chosen,
      files going to folders the game doesn't read, empty files, BSAs without their plugin,
      and more (codes FOMOD1xx below). For a mod folder with fomod/fomod.json it checks the
      project (and what build would write from it) and says when ModuleConfig.xml is out of
      date. Findings point at the JSON pointer of the problem ("/steps/1/groups/0/options/2").
      Run it as the last step of every change, and whenever asked to review a FOMOD.
      --json gives {"valid", "errors", "warnings", "notes", "hiddenNotes", "findings": [{"severity",
      "code", "message", "where", "context", "file", "line"}]}.

  build and check show errors and warnings only; notes (harmless, informational) are counted
  but hidden unless --all is given. You don't need --all.

  fomod-tool validate <archive|mod folder> [--json] [--stop-patterns <file>] [--no-lint] [--strict]
      The XML-level checks only (FOMOD0xx and LINT codes), notes included. Prefer `check`.

  fomod-tool lint <file.xml|archive|folder> [--json] [--no-schema] [--strict]
      Encoding, well-formedness, schema and style checks on XML files.

  fomod-tool format <file.xml> [--indent N] [--write]
      Pretty-prints XML (like xmllint --format). --indent 0 uses tabs.

  fomod-tool schema          prints the JSON Schema of fomod.json
  fomod-tool help            prints this text (also --help, -h)
  fomod-tool --version

  Exit codes: 0 = done, no errors (--strict: no warnings either); 1 = problems found (or
  fomod.json has errors); 2 = usage error, unreadable input, or a file it won't overwrite.

WORKFLOW

  New installer:
    1. Lay the mod out in a folder exactly as it will be packed: the archive's root is this
       folder. Typical layout: one folder per choice, e.g. "00 Core/", "10 Textures 2K/",
       "10 Textures 4K/", each holding files as they go into the game's Data folder
       ("10 Textures 2K/textures/...").
    2. fomod-tool new <mod folder> --infer --data <the game's Data folder>
       Confirm the guesses it lists with the mod's author and run it again with the answers.
    3. Edit <mod folder>/fomod/fomod.json (format below): better names, descriptions, images,
       and whatever the notes say it couldn't place.
    4. fomod-tool build <mod folder>. Fix every error and warning it reports; repeat until
       it reports none.
    5. Pack the folder's contents (zip or 7z) so that "fomod/" is at the archive's root.
       fomod/fomod.json may stay in the archive: installers never install it.

  Change an existing installer:
    1. fomod-tool export-json <mod folder> --write   (for an archive: unpack it first)
    2. Edit fomod/fomod.json.
    3. fomod-tool build <mod folder> --force   (the first time only: the old ModuleConfig.xml
       wasn't written by fomod-tool). Fix what it reports; repeat.

  Review an existing FOMOD (an archive or a folder): fomod-tool check <archive or folder>.

  Read the notes export-json prints: they say where the result differs from the original
  (XmlScript 1.0 to 4.0 converted to 5.0, parts the installer couldn't read).

)HELP") + std::string(
R"HELP(PROJECT FILE: fomod.json (format 1)

  A JSON object (comments // and /* */ are allowed). Unknown keys are errors. Keys marked *
  are required. Every path is relative to the mod folder (the archive root) and may use / or \.

  {
    "format": 1,                           * always 1
    "info": { ... },                         fomod/info.xml (mod manager metadata); omit = leave info.xml alone
    "module": { ... },                     * the installer's header
    "requiredFiles": [ <item>, ... ],        always installed
    "stepOrder": "Explicit",                 order of steps (see ORDER)
    "steps": [ <step>, ... ],                the pages of the installer; may be empty
    "conditionalFiles": [ {"when": <condition>*, "files": [<item>, ...]*}, ... ]
                                             installed after the last step when "when" holds
  }

  info:   {"name", "author", "version", "machineVersion", "id", "website", "description":
           strings; "categories": [strings] (Nexus categories, written as <Groups>);
           "other": [{"element": "Name", "text": "..."} or {"xml": "<Raw>...</Raw>"}]}

  module: {"name"*: the title at the top of the installer,
           "position": "Left" | "Right" | "RightOfImage" (title position; default Left),
           "colour": "RRGGBB" (title colour; default "000000"),
           "image": {"path": "fomod/images/header.png", "showImage": true, "showFade": true,
                     "height": -1},   header image; all keys optional
           "dependencies": <condition>   the mod refuses to install unless it holds}

  step:   {"name"*: page title,
           "visible": <condition>   the page is skipped unless it holds (checked when reached),
           "groupOrder": ORDER (default Explicit),
           "groups"*: [<group>, ...] at least one}

  group:  {"name"*: heading,
           "type"*: one of
              "SelectExactlyOne"  radio buttons, exactly one
              "SelectAtMostOne"   radio buttons, one or none
              "SelectAtLeastOne"  checkboxes, one or more
              "SelectAny"         checkboxes, any number
              "SelectAll"         every option, fixed,
           "optionOrder": ORDER (default Explicit),
           "options"*: [<option>, ...] at least one}

  option: {"name"*: label,
           "type": TYPE or {"default": TYPE*, "patterns"*: [{"when": <condition>*, "type": TYPE*}, ...]}
                   (default "Optional"; with patterns, the first pattern whose "when" holds
                   decides, else "default"),
           "description": text shown when the option is highlighted (trimmed; newlines kept),
           "image": "fomod/images/option.png" (shown with the description),
           "files": [<item>, ...] installed when the option is chosen,
           "flags": [{"name"*: "flag", "value"*: "text"}, ...] set when the option is chosen}

  TYPE:   "Required"      always selected, can't be unselected
          "Recommended"   selected at the start
          "Optional"      the user's choice
          "CouldBeUsable" like Optional (shown as possibly usable)
          "NotUsable"     can't be selected

  <item>: {"file": "path/in/mod.esp"} or {"folder": "path/in/mod"}       * exactly one of the two
          "destination": where it goes, relative to the game's Data folder.
              file:   the full target path ("x.esp", "textures/a.dds"). Omitted = the same
                      as the source path, which is rarely right when the source sits inside
                      an option folder. "" = straight into Data under its own name. Never end it
                      in /: the installer then makes that folder and leaves the file out.
              folder: the folder its contents go into. "" = straight into Data. Omitted =
                      the source path.
          "priority": whole number (default 0). When two items install the same target, the
              higher priority wins (a tie goes to the source path that sorts later). A
              "file" item counts as priority - 1000000000 in requiredFiles and as priority +
              1000000000 in conditionalFiles, so those lose and win against option files;
              "folder" items count as their own priority wherever they are.
          "alwaysInstall": true = installed even when its option isn't chosen.
          "installIfUsable": true = installed even when its option isn't chosen, unless the
              option is NotUsable.

  ORDER:  "Explicit" = the order in the file (the default in fomod.json); "Ascending" or
          "Descending" = sorted by name. (The XML default is Ascending; build always writes
          the order.)

)HELP") + std::string(
R"HELP(GOOD PRACTICE (check warns about the first three)

  1. Deselect, don't block. When an option suits only some setups (a patch for another mod, a
     DLL for one game version), make it "Optional" by default and "Recommended" when the setup
     is detected. Don't make it "NotUsable", and don't hide its page with "visible": detection
     fails when a plugin is installed but disabled or the manager can't read the game version,
     and then the user can't choose the right option at all.
  2. Plugins (.esp/.esm/.esl) and archives (.bsa/.ba2) go straight into Data (destination
     ""), never into a subfolder. An archive loads only with a plugin of the same name
     ("MyMod.bsa" and "MyMod - Textures.bsa" with "MyMod.esp"); install them together.
     A patch crashes the game when one of its masters is missing: test all of them, except
     those another tested plugin already needs itself.
  3. Every file in the mod should be installed by something, except readmes and images.
     That goes for game files inside fomod/ too: nothing there installs by itself.
  4. A folder item installs the folder's contents into its destination. When an option
     folder is laid out like Data ("10 Textures 2K/textures/..."), use {"folder": "10 Textures
     2K", "destination": ""}. When the folder holds only part of the path (a "Sound" folder),
     the destination must name that part ("destination": "Sound").
  5. Files that are always needed go in "requiredFiles", not on a page with one fixed option.
  6. A single on/off choice is a "SelectAny" group with one option.
  7. Images can be anywhere in the mod; "fomod/images/" is the custom. Use PNG or JPEG.

RECIPES

  Patch for another mod (pre-selected when that mod is active, choosable always):
    {"name": "USSEP patch", "files": [{"file": "Patches/MyMod - USSEP.esp", "destination": "MyMod - USSEP.esp"}],
     "type": {"default": "Optional", "patterns": [{"when": {"plugin": "Unofficial Skyrim Special Edition Patch.esp", "state": "Active"}, "type": "Recommended"}]}}

  One of two builds by game version, for example SE (1.5.97) and AE (1.6.640+). There is no
  "not" or "less than" condition: give both options the same test, with opposite types.
  Group type "SelectExactlyOne":
    {"name": "AE (1.6.640 and later)", "files": [{"folder": "AE", "destination": ""}],
     "type": {"default": "Optional", "patterns": [{"when": {"gameVersion": "1.6.640"}, "type": "Recommended"}]}}
    {"name": "SE (1.5.97)", "files": [{"folder": "SE", "destination": ""}],
     "type": {"default": "Recommended", "patterns": [{"when": {"gameVersion": "1.6.640"}, "type": "Optional"}]}}

  Patches for patches: "A + B" is needed only with both the A patch and the B patch. Don't make
  it a choice. Give those two options a flag each and install it from "conditionalFiles":
    {"when": {"all": [{"flag": "A patch", "value": "On"}, {"flag": "B patch", "value": "On"}]},
     "files": [{"file": "MyMod - A + B patch.esp", "destination": "MyMod - A + B patch.esp"}]}

  Patches for many mods of one family: a first page "Which of these do you use?" whose options
  only set a flag (Recommended when that mod is active), then a page of patches for each, with
  "visible": {"flag": "<mod>", "value": "On"}. The page depends on the user's choice, not on
  detection, so nothing becomes unreachable.

  A merged mod that replaces some of the patches: ask for it on an early page (flag "merged"),
  and let the patches it replaces start deselected. The first rule that holds decides:
    "type": {"default": "Optional", "patterns": [
      {"when": {"flag": "merged", "value": "On"}, "type": "Optional"},
      {"when": {"plugin": "A.esp", "state": "Active"}, "type": "Recommended"}]}

  A mod that can't be detected (loose files only), or versions of a mod that share a plugin
  name: ask, with an option that sets a flag, and test the flag instead of a plugin.

  Choices that depend on earlier choices: set a flag on the earlier option
  ("flags": [{"name": "body", "value": "CBBE"}]) and test it later ({"flag": "body", "value":
  "CBBE"}) in a later page's "visible", an option's type pattern, or "conditionalFiles". A flag
  is only set once its page has been passed, so test it on later pages only.

)HELP") + std::string(
R"HELP(CONDITIONS

  <condition> is one of:
    {"all": [<condition>, ...]}                    every one holds
    {"any": [<condition>, ...]}                    at least one holds
    {"plugin": "Name.esp", "state": "Active"}      state: "Active" (installed and enabled),
                                                   "Inactive" (installed, disabled), "Missing";
                                                   the name is matched ignoring case
    {"flag": "name", "value": "text"}              the flag currently has exactly this value;
                                                   "value": "" means the flag isn't set
    {"gameVersion": "1.6.1170"}                    the game is at least this version
    {"skseVersion" | "f4seVersion" | "foseVersion" | "nvseVersion": "2.2.3"}
                                                   that script extender is installed, at least
                                                   this version (the mod manager must support it)
    {"fommVersion": "0.13.21"}                     the mod manager reports at least this version
  "all" and "any" nest freely. An empty "all" always holds; an empty "any" never does.

  Flags are set by the options chosen so far: a step's "visible" sees the choices of earlier
  steps; "conditionalFiles" see the final choices. Flag values are compared exactly.

  Careful: in Vortex, a script extender version condition inside an option's "type" patterns
  makes the whole installer fail when that extender isn't installed. Keep extender tests out
  of option types only: in "module.dependencies" (to require SKSE), "visible" and
  "conditionalFiles" they're fine.

)HELP") + std::string(
R"HELP(CHECKS (check, build and validate)

  Each problem is "<where>: <severity> <CODE>: <message>"; --json gives the same as JSON.
  FOMOD000 no installer script            FOMOD020 a file source isn't in the mod
  FOMOD001 several installer scripts      FOMOD021 a file source is a folder
  FOMOD002 script found only by a partial name   FOMOD022 a folder source is empty or missing
  FOMOD003 root-level script/script.txt   FOMOD023 an image isn't in the mod
  FOMOD004 script unreadable              FOMOD024 destination absolute or climbs out with ..
  FOMOD005 stop patterns invalid          FOMOD025 a folder can't be installed
  FOMOD010 XML not well-formed            FOMOD026 module name empty
  FOMOD011 DOCTYPE present                FOMOD030 flag tested but never set
  FOMOD012 no schema location             FOMOD031 flag set but never tested
  FOMOD013 unsupported schema version     FOMOD032 duplicate step, group or option names
  FOMOD014 schema violation               FOMOD033 group type rewritten by the installer
  FOMOD015 the installer can't load it    FOMOD034 alwaysInstall/installIfUsable 1 or 0
  FOMOD016 not UTF-8 and no BOM           FOMOD035 info.xml not well-formed
  FOMOD017 declared encoding disagrees
  LINT001-LINT006: style (line endings, trailing spaces, tabs mixed with spaces, no XML
  declaration, paths with spaces at either end, empty option descriptions).

  What the installer does with the files (check and build):
  FOMOD101 files nothing installs           FOMOD114 empty file installed
  FOMOD102 condition can never hold, and    FOMOD115 archive without its plugin
           what that blocks                 FOMOD116 one folder spelled with different capitals
  FOMOD104 flag tested before it can be set FOMOD117 Recommended twice in a pick-one group, or
  FOMOD105 two items write one file with             every option can be NotUsable
           the same priority                FOMOD118 a page or group with no real choice
  FOMOD106 option that does nothing         FOMOD119 type rule that never applies or changes nothing
  FOMOD107 option that can never be chosen  FOMOD120 condition on a plugin this mod installs
  FOMOD110 path Windows can't store         FOMOD121 option blocked or page hidden by detection
  FOMOD111 path that may pass 260 chars     FOMOD122 system or backup files (Thumbs.db...)
  FOMOD112 file in a folder the game        FOMOD123 image managers can't show
           doesn't read                     FOMOD124 the same file installed twice
  FOMOD113 "Data/" inside a destination     FOMOD125 ModuleConfig.xml out of date with fomod.json
                                            FOMOD126 sorted order differs from the written order
  FOMOD128 a condition names a plugin that   FOMOD127 info without name, author or version
           can't exist ("Mod" for "Mod.esp") FOMOD129 a file's destination ends in a slash
  FOMOD130 a folder item without a folder
  Errors stop the mod installing correctly; fix warnings too unless they're intended; notes
  are information.

  Project errors (build, check) name the JSON pointer of the problem, for example
  "fomod.json: /steps/0/groups/1/type: must be one of SelectAtLeastOne, ...".

)HELP") + std::string(
R"HELP(EXAMPLE

  Mod folder:
    00 Core/MyMod.esp
    10 Textures 2K/textures/mymod/...
    10 Textures 4K/textures/mymod/...
    20 Patch USSEP/MyMod - USSEP.esp
    fomod/images/2k.png, fomod/images/4k.png

  fomod/fomod.json:
  {
    "format": 1,
    "info": {"name": "My Mod", "author": "Me", "version": "1.0", "website": "https://www.nexusmods.com/skyrimspecialedition/mods/0"},
    "module": {"name": "My Mod"},
    "requiredFiles": [{"folder": "00 Core", "destination": ""}],
    "steps": [
      {"name": "Textures",
       "groups": [{"name": "Resolution", "type": "SelectExactlyOne", "options": [
         {"name": "2K", "type": "Recommended", "description": "For most systems.", "image": "fomod/images/2k.png",
          "files": [{"folder": "10 Textures 2K", "destination": ""}]},
         {"name": "4K", "description": "Needs 8 GB of VRAM.", "image": "fomod/images/4k.png",
          "files": [{"folder": "10 Textures 4K", "destination": ""}]}]}]},
      {"name": "Patches",
       "groups": [{"name": "Patches", "type": "SelectAny", "options": [
         {"name": "USSEP",
          "type": {"default": "Optional", "patterns": [{"when": {"plugin": "Unofficial Skyrim Special Edition Patch.esp", "state": "Active"}, "type": "Recommended"}]},
          "description": "For the Unofficial Skyrim Special Edition Patch.",
          "files": [{"file": "20 Patch USSEP/MyMod - USSEP.esp", "destination": "MyMod - USSEP.esp"}]}]}]}
    ]
  }

  Then: fomod-tool build "My Mod"   -> fomod/ModuleConfig.xml, fomod/info.xml, and the report.
)HELP");
        return text.c_str();
    }

    const char *JsonSchema()
    {
        static const std::string text = std::string(
R"JSON({
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "title": "fomod-tool project (fomod.json), format 1",
  "description": "A FOMOD installer (XmlScript 5.0) and its info.xml. Build with: fomod-tool build <mod folder>. Reference: fomod-tool help.",
  "type": "object",
  "required": ["format", "module"],
  "additionalProperties": false,
  "properties": {
    "$schema": {"type": "string"},
    "format": {"const": 1},
    "info": {"$ref": "#/$defs/info"},
    "module": {"$ref": "#/$defs/module"},
    "requiredFiles": {"type": "array", "items": {"$ref": "#/$defs/item"}, "description": "Always installed."},
    "stepOrder": {"$ref": "#/$defs/order"},
    "steps": {"type": "array", "items": {"$ref": "#/$defs/step"}},
    "conditionalFiles": {
      "type": "array",
      "description": "Installed after the last step when 'when' holds.",
      "items": {
        "type": "object", "additionalProperties": false, "required": ["when", "files"],
        "properties": {
          "when": {"$ref": "#/$defs/condition"},
          "files": {"type": "array", "minItems": 1, "items": {"$ref": "#/$defs/item"}}
        }
      }
    }
  },
  "$defs": {
    "text": {"type": "string", "pattern": "^[^\\u0000-\\u0008\\u000B\\u000C\\u000E-\\u001F\\uFFFE\\uFFFF]*$"},
    "order": {"enum": ["Explicit", "Ascending", "Descending"], "description": "Explicit = the order in this file (default); Ascending/Descending = sorted by name."},
    "optionType": {"enum": ["Required", "Recommended", "Optional", "CouldBeUsable", "NotUsable"]},
    "info": {
      "type": "object", "additionalProperties": false,
      "properties": {
        "name": {"$ref": "#/$defs/text"}, "author": {"$ref": "#/$defs/text"}, "version": {"$ref": "#/$defs/text"},
        "machineVersion": {"$ref": "#/$defs/text"}, "id": {"$ref": "#/$defs/text"}, "website": {"$ref": "#/$defs/text"},
        "description": {"$ref": "#/$defs/text"},
        "categories": {"type": "array", "items": {"$ref": "#/$defs/text"}},
        "other": {
          "type": "array",
          "items": {
            "oneOf": [
              {"type": "object", "additionalProperties": false, "required": ["element"],
               "properties": {"element": {"type": "string", "pattern": "^(?![Xx][Mm][Ll])[A-Za-z_][A-Za-z0-9_.-]*$"}, "text": {"$ref": "#/$defs/text"}}},
              {"type": "object", "additionalProperties": false, "required": ["xml"], "properties": {"xml": {"type": "string"}}}
            ]
          }
        }
      }
    },
    "module": {
      "type": "object", "additionalProperties": false, "required": ["name"],
      "properties": {
        "name": {"$ref": "#/$defs/text"},
        "position": {"enum": ["Left", "Right", "RightOfImage"]},
        "colour": {"type": "string", "pattern": "^([0-9A-Fa-f]{2}){1,4}$"},
        "image": {
          "type": "object", "additionalProperties": false,
          "properties": {
            "path": {"$ref": "#/$defs/text"}, "showImage": {"type": "boolean"}, "showFade": {"type": "boolean"},
            "height": {"type": "integer", "minimum": -2147483648, "maximum": 2147483647}
          }
        },
        "dependencies": {"$ref": "#/$defs/condition"}
      }
    },
)JSON") + std::string(
R"JSON(    "step": {
      "type": "object", "additionalProperties": false, "required": ["name", "groups"],
      "properties": {
        "name": {"$ref": "#/$defs/text"},
        "visible": {"$ref": "#/$defs/condition"},
        "groupOrder": {"$ref": "#/$defs/order"},
        "groups": {"type": "array", "minItems": 1, "items": {"$ref": "#/$defs/group"}}
      }
    },
    "group": {
      "type": "object", "additionalProperties": false, "required": ["name", "type", "options"],
      "properties": {
        "name": {"$ref": "#/$defs/text"},
        "type": {"enum": ["SelectExactlyOne", "SelectAtMostOne", "SelectAtLeastOne", "SelectAny", "SelectAll"]},
        "optionOrder": {"$ref": "#/$defs/order"},
        "options": {"type": "array", "minItems": 1, "items": {"$ref": "#/$defs/option"}}
      }
    },
    "option": {
      "type": "object", "additionalProperties": false, "required": ["name"],
      "properties": {
        "name": {"$ref": "#/$defs/text"},
        "type": {
          "oneOf": [
            {"$ref": "#/$defs/optionType"},
            {"type": "object", "additionalProperties": false, "required": ["default", "patterns"],
             "properties": {
               "default": {"$ref": "#/$defs/optionType"},
               "patterns": {"type": "array", "minItems": 1, "items": {
                 "type": "object", "additionalProperties": false, "required": ["when", "type"],
                 "properties": {"when": {"$ref": "#/$defs/condition"}, "type": {"$ref": "#/$defs/optionType"}}}}
             }}
          ]
        },
        "description": {"$ref": "#/$defs/text"},
        "image": {"$ref": "#/$defs/text"},
        "files": {"type": "array", "items": {"$ref": "#/$defs/item"}},
        "flags": {"type": "array", "items": {
          "type": "object", "additionalProperties": false, "required": ["name", "value"],
          "properties": {"name": {"$ref": "#/$defs/text"}, "value": {"$ref": "#/$defs/text"}}}}
      }
    },
    "item": {
      "type": "object", "additionalProperties": false,
      "oneOf": [{"required": ["file"]}, {"required": ["folder"]}],
      "properties": {
        "file": {"$ref": "#/$defs/text"},
        "folder": {"$ref": "#/$defs/text"},
        "destination": {"$ref": "#/$defs/text"},
        "priority": {"type": "integer", "minimum": -2147483648, "maximum": 2147483647},
        "alwaysInstall": {"type": "boolean"},
        "installIfUsable": {"type": "boolean"}
      }
    },
    "condition": {
      "oneOf": [
        {"type": "object", "additionalProperties": false, "required": ["all"],
         "properties": {"all": {"type": "array", "items": {"$ref": "#/$defs/condition"}}}},
        {"type": "object", "additionalProperties": false, "required": ["any"],
         "properties": {"any": {"type": "array", "items": {"$ref": "#/$defs/condition"}}}},
        {"type": "object", "additionalProperties": false, "required": ["plugin", "state"],
         "properties": {"plugin": {"$ref": "#/$defs/text"}, "state": {"enum": ["Active", "Inactive", "Missing"]}}},
        {"type": "object", "additionalProperties": false, "required": ["flag", "value"],
         "properties": {"flag": {"$ref": "#/$defs/text"}, "value": {"$ref": "#/$defs/text"}}},
        {"type": "object", "additionalProperties": false, "required": ["gameVersion"], "properties": {"gameVersion": {"$ref": "#/$defs/text"}}},
        {"type": "object", "additionalProperties": false, "required": ["skseVersion"], "properties": {"skseVersion": {"$ref": "#/$defs/text"}}},
        {"type": "object", "additionalProperties": false, "required": ["f4seVersion"], "properties": {"f4seVersion": {"$ref": "#/$defs/text"}}},
        {"type": "object", "additionalProperties": false, "required": ["foseVersion"], "properties": {"foseVersion": {"$ref": "#/$defs/text"}}},
        {"type": "object", "additionalProperties": false, "required": ["nvseVersion"], "properties": {"nvseVersion": {"$ref": "#/$defs/text"}}},
        {"type": "object", "additionalProperties": false, "required": ["fommVersion"], "properties": {"fommVersion": {"$ref": "#/$defs/text"}}}
      ]
    }
  }
}
)JSON");
        return text.c_str();
    }
}
