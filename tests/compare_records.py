"""Compares two fomod-test --record files (e.g. the .NET reference build vs the C++ build).

Every callback payload (StartDialog header JSON, UpdateState step JSON, plugin/version
queries) and every install result must match byte for byte. Errors are compared by .NET
exception type only: the libraries word messages differently (libxml2 vs System.Xml) and
the reference appends stack traces.

usage: python compare_records.py reference.jsonl candidate.jsonl [--show N]
"""
import json
import re
import sys


def load(path):
    out = {}
    with open(path, encoding="utf-8", newline="\n") as f:
        for line in f:
            line = line.strip()
            if line:
                rec = json.loads(line)
                out[rec["test"]] = rec
    return out


def error_type(text):
    # "System.AggregateException: ... ---> Some.Type: message" -> Some.Type
    m = re.search(r"--->\s*([\w.]+(?:Exception|Error))", text)
    if m:
        return m.group(1)
    m = re.match(r"\s*([\w.]+(?:Exception|Error))", text)
    return m.group(1) if m else text.split(":")[0]


def events(rec):
    # file reads are an implementation detail (the reference also reads via FileExists)
    return [e for e in rec.get("events", []) if e.get("cb") != "ReadFileContent"]


def main():
    args = sys.argv[1:]
    show = 3
    if "--show" in args:
        i = args.index("--show")
        show = int(args[i + 1])
        del args[i:i + 2]
    ref, cand = load(args[0]), load(args[1])
    failures = 0
    for name in ref:
        if name not in cand:
            print(f"MISSING  {name}")
            failures += 1
            continue
        a, b = ref[name], cand[name]
        problems = []
        if "supported" in a:
            if a["supported"] != b.get("supported"):
                problems.append(f"test_supported differs:\n    ref:  {a['supported']}\n    cand: {b.get('supported')}")
        else:
            ea, eb = events(a), events(b)
            if ea != eb:
                n = min(len(ea), len(eb))
                first = next((i for i in range(n) if ea[i] != eb[i]), n)
                problems.append(f"callback #{first} differs ({len(ea)} vs {len(eb)} callbacks)")
                for k in range(first, min(first + show, max(len(ea), len(eb)))):
                    problems.append(f"    ref:  {json.dumps(ea[k], ensure_ascii=False) if k < len(ea) else '-'}")
                    problems.append(f"    cand: {json.dumps(eb[k], ensure_ascii=False) if k < len(eb) else '-'}")
            if ("error" in a) != ("error" in b):
                problems.append(f"outcome differs:\n    ref:  {a.get('error', a.get('result'))[:400]}\n    cand: {b.get('error', b.get('result'))[:400]}")
            elif "error" in a:
                ta, tb = error_type(a["error"]), error_type(b["error"])
                if ta != tb:
                    problems.append(f"error type differs: {ta} vs {tb}\n    ref:  {a['error'][:300]}\n    cand: {b['error'][:300]}")
            elif a.get("result") != b.get("result"):
                problems.append(f"result differs:\n    ref:  {a.get('result')}\n    cand: {b.get('result')}")
        if problems:
            failures += 1
            print(f"DIFF     {name}")
            for p in problems:
                print("  " + p)
        else:
            print(f"same     {name}")
    for name in cand:
        if name not in ref:
            print(f"EXTRA    {name}")
    print(f"{len(ref) - failures} identical, {failures} different")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
