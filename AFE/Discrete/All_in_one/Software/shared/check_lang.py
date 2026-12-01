#!/usr/bin/env python3
"""check_lang.py - checks of the language files (SOFTWARE_PLAN.md section 7, S6)

    python3 shared/check_lang.py            # LANG CHECK PASSED / LANG CHECK FAILED
    python3 shared/check_lang.py --harvest  # core.* entries for the texts of afecore without one

Files: shared/lang/<code>.json  {"lang", "name", "decimal", "plural", "texts": {key: text | {form: text}}}
       shared/lang/<code>/help/*.md

Checks
  - every file is UTF-8 and valid JSON with the fields above;
  - UI keys: every tr("key") / tr_n("key", ...) of win/afeui/src and win/afecore/src (plus
    the keys named in "// tr-keys: a.b c.d" comments, for keys built at run time) is in
    en.json, and every UI key of en.json is used;
  - data keys (limit.*, proc.*: synthesized from shared/json like the C++ Lang does; core.*:
    in en.json): every English text that afecore puts into results, notes and operator
    prompts (harvested from note(), new_result(), measure(), confirm() calls) has a core.*
    pattern, and every core.* pattern still matches such a text;
  - every other language has every key of English (UI and data), no key English lacks, the
    same placeholders, and plural forms valid for its rule;
  - every help page of English exists in every other language (and is UTF-8).
"""
import glob
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SW = os.path.dirname(HERE)
LANG = os.path.join(HERE, "lang")
SRC_UI = [os.path.join(SW, "win", "afeui", "src"), os.path.join(SW, "win", "afecore", "src")]
SRC_CORE = os.path.join(SW, "win", "afecore", "src")

PLURAL_FORMS = {"en": {"one", "other"}, "ru": {"one", "few", "many", "other"}}
DATA_PREFIXES = ("limit.", "proc.", "core.")
PH_RE = re.compile(r"\{(\d+)(?::[^}]*)?\}")
# tr("key") / tr_n("key", ..): the literal is the whole key argument
TR_RE = re.compile(r'\btr(?:_n)?\(\s*"([A-Za-z0-9_.\-]+)"\s*[,)]')
# any other literal that is a key counts as used: tr(cond ? "a" : "b"), arrays of keys
LIT_RE = re.compile(r'"([a-z][a-z0-9_]*\.[A-Za-z0-9_.\-]+)"')
TRKEYS_RE = re.compile(r"//\s*tr-keys:\s*(.*)")


def squeeze(s):
    return " ".join(s.split())


def canon(s):
    """text with every placeholder as {}"""
    return PH_RE.sub("{}", squeeze(s))


# ====================================================================== files
def read_json(path, problems):
    try:
        raw = open(path, "rb").read()
        text = raw.decode("utf-8")
    except UnicodeDecodeError as e:
        problems.append("%s: not UTF-8 (%s)" % (path, e))
        return None
    try:
        return json.loads(text)
    except ValueError as e:
        problems.append("%s: invalid JSON (%s)" % (path, e))
        return None


def data_keys():
    """English data keys synthesized from shared/json (as afe::Lang does)"""
    out = {}
    lim = json.load(open(os.path.join(HERE, "json", "aio_limits.json"), encoding="utf-8"))
    for k, v in lim["limits"].items():
        out["limit." + k] = squeeze(v["desc"])
    for path in sorted(glob.glob(os.path.join(HERE, "json", "procedures", "*.json"))):
        p = json.load(open(path, encoding="utf-8"))
        pid = p["id"]
        if p.get("title"):
            out["proc.%s.title" % pid] = squeeze(p["title"])
        for st in p["steps"]:
            k = "proc.%s.%s" % (pid, st["id"])
            for f in ("title", "text", "confirm"):
                if isinstance(st.get(f), str) and st[f].strip():
                    out["%s.%s" % (k, f)] = squeeze(st[f])
            for m in st.get("measure") or []:
                if m.get("prompt"):
                    out["%s.m.%s" % (k, m["key"])] = squeeze(m["prompt"])
    return out


# ====================================================================== sources
def sources(dirs, ext=(".cpp", ".hpp")):
    for d in dirs:
        for root, _, files in os.walk(d):
            for f in sorted(files):
                if f.endswith(ext):
                    yield os.path.join(root, f)


def used_ui_keys(known=()):
    """keys used by the code: tr("key") calls and // tr-keys: comments (these must exist),
    plus literals equal to a known key (ternaries, key arrays)"""
    keys, lits = {}, {}
    for path in sources(SRC_UI):
        text = open(path, encoding="utf-8").read()
        for m in TR_RE.finditer(text):
            keys.setdefault(m.group(1), path)
        for m in LIT_RE.finditer(text):
            if m.group(1) in known:
                lits.setdefault(m.group(1), path)
        for m in TRKEYS_RE.finditer(text):
            for k in m.group(1).split():
                keys.setdefault(k, path)
    return keys, lits


def _call_args(text, start):
    """the argument list text of the call whose '(' is at start; split at top-level commas"""
    depth, i, args, cur, in_str = 0, start, [], "", False
    while i < len(text):
        c = text[i]
        if in_str:
            cur += c
            if c == "\\":
                cur += text[i + 1]
                i += 1
            elif c == '"':
                in_str = False
        elif c == '"':
            in_str = True
            cur += c
        elif c in "([{":
            depth += 1
            if depth > 1:
                cur += c
        elif c in ")]}":
            depth -= 1
            if depth == 0:
                args.append(cur.strip())
                return args
            cur += c
        elif c == "," and depth == 1:
            args.append(cur.strip())
            cur = ""
        else:
            cur += c
        i += 1
    return args


LIT_RE = re.compile(r'"((?:[^"\\]|\\.)*)"')
PRINTF_RE = re.compile(r"%[-+ #0]*\d*(?:\.\d+)?(?:hh|h|ll|l|z)?[diouxXeEfgGcs]")


def _texts_of(expr):
    """English texts an argument expression can produce, placeholders as {n}"""
    expr = expr.strip()
    if not expr or '"' not in expr:
        return []
    m = re.match(r"^fmt\s*\(", expr)
    if m:
        args = _call_args(expr, m.end() - 1)
        lits = LIT_RE.findall(args[0]) if args else []
        if not lits:
            return []
        f = "".join(lits).replace("%%", "\x00")
        n = [0]

        def ph(_):
            n[0] += 1
            return "{%d}" % (n[0] - 1)
        return [PRINTF_RE.sub(ph, f).replace("\x00", "%")]
    # c ? "a" : "b"  (top level)
    depth, q = 0, -1
    in_str = False
    for i, c in enumerate(expr):
        if c == '"' and (i == 0 or expr[i - 1] != "\\"):
            in_str = not in_str
        elif not in_str:
            if c in "([":
                depth += 1
            elif c in ")]":
                depth -= 1
            elif c == "?" and depth == 0:
                q = i
                break
    if q >= 0:
        rest = expr[q + 1:]
        colon = rest.rfind(":")
        return _texts_of(rest[:colon]) + _texts_of(rest[colon + 1:])
    # "a" + x + "b" (adjacent literals joined)
    parts, depth, cur, in_str = [], 0, "", False
    for i, c in enumerate(expr):
        if c == '"' and (i == 0 or expr[i - 1] != "\\"):
            in_str = not in_str
        if not in_str and c in "([":
            depth += 1
        if not in_str and c in ")]":
            depth -= 1
        if not in_str and c == "+" and depth == 0:
            parts.append(cur.strip())
            cur = ""
        else:
            cur += c
    parts.append(cur.strip())
    out, n = "", 0
    for p in parts:
        lits = LIT_RE.findall(p)
        if lits and LIT_RE.sub("", p).strip() == "":
            out += "".join(lits)
        else:
            out += "{%d}" % n
            n += 1
    if not out.replace("{", "").strip("0123456789}"):
        return []
    return [out]


# call -> index of the argument that is the English text
TEXT_CALLS = {"note": 0, "confirm": 0, "new_result": 1, "measure": 1, "result": 2, "judge": 2, "add_verdict": 1}
CALL_RE = re.compile(r"\b(note|confirm|new_result|measure|result|judge|add_verdict)\s*\(")
# core.fmt.* keys are generic patterns (e.g. "{0}, {1}": a cable test title and its
# direction); they are exempt from the "matches no text" check


# units are not words to translate (mirrors technical() in win/afecore/src/lang.cpp)
UNITS = {"ms", "us", "ns", "ps", "Hz", "kHz", "MHz", "GHz", "mV", "mA", "uA", "dB", "dBm", "ppm", "ohm", "pF", "nF", "Bd"}


def technical(t):
    """True: no word to translate (identifiers, register names, numbers, units), e.g.
    "TX.STATUS {'MMCM_LOCKED': 1}", "DP (J)"; Lang::tx passes such a text through"""
    t = PH_RE.sub(" ", t)
    for m in re.finditer(r"[A-Za-z]+", t):
        a, b = m.start(), m.end()
        if (a > 0 and (t[a - 1] == "_" or t[a - 1].isdigit())) or (b < len(t) and (t[b] == "_" or t[b].isdigit())):
            continue   # part of an identifier
        w = m.group(0)
        if len(w) >= 2 and w not in UNITS and any(c.islower() for c in w[1:]):
            return False
    return True


def harvest():
    """{canonical text: (text, where)} of the English texts afecore (and the UI's confirms) produce"""
    found = {}
    for path in sources(SRC_UI, (".cpp",)):   # afecore and the UI (its confirms)
        text = open(path, encoding="utf-8").read()
        for m in CALL_RE.finditer(text):
            line = text.count("\n", 0, m.start()) + 1
            pre = text[text.rfind("\n", 0, m.start()) + 1:m.start()]
            if "//" in pre or re.search(r"\b(bool|void|ResultPtr|std::optional<double>|virtual)\s+$", pre):
                continue   # a declaration or a comment
            args = _call_args(text, m.end() - 1)
            k = TEXT_CALLS[m.group(1)]
            if len(args) <= k:
                continue
            for t in _texts_of(args[k]):
                t = bytes(t, "utf-8").decode("unicode_escape") if "\\" in t else t
                words = PH_RE.sub("", t)
                if re.fullmatch(r"[a-z_]+", words.strip()) or sum(c.isalpha() for c in words) < 3 or technical(t):
                    continue   # a log tag ("confirm"), a pure format ("{0}, {1}") or no word to translate
                found.setdefault(canon(t), (squeeze(t), "%s:%d" % (os.path.relpath(path, SW), line)))
        # step notes assigned directly: e["note"] = "..."
        for m in re.finditer(r'\["note"\]\s*=\s*([^;]+);', text):
            line = text.count("\n", 0, m.start()) + 1
            for t in _texts_of(m.group(1)):
                if sum(c.isalpha() for c in PH_RE.sub("", t)) >= 3 and not technical(t):
                    found.setdefault(canon(t), (squeeze(t), "%s:%d" % (os.path.relpath(path, SW), line)))
        # titles of the cable tests: {"Y1", {hs_capture, "HS capture over the cable"}}
        for m in re.finditer(r'\{"Y\d+",\s*\{\w+,\s*"([^"]+)"\}\}', text):
            line = text.count("\n", 0, m.start()) + 1
            found.setdefault(canon(m.group(1)), (squeeze(m.group(1)), "%s:%d" % (os.path.relpath(path, SW), line)))
    return found


# ====================================================================== checks
def placeholders(t):
    if isinstance(t, dict):
        s = set()
        for v in t.values():
            s |= placeholders(v)
        return s
    return set(int(i) for i in PH_RE.findall(t))


def main(argv):
    problems = []
    files = sorted(glob.glob(os.path.join(LANG, "*.json")))
    langs = {}
    for f in files:
        d = read_json(f, problems)
        if d is None:
            continue
        code = os.path.splitext(os.path.basename(f))[0]
        for k in ("lang", "name", "decimal", "plural", "texts"):
            if k not in d:
                problems.append("%s: no '%s'" % (f, k))
        if d.get("lang") != code:
            problems.append("%s: lang is %r, file name says %r" % (f, d.get("lang"), code))
        langs[code] = d
    if "en" not in langs:
        print("LANG CHECK FAILED: no shared/lang/en.json")
        return 1
    en = dict(langs["en"].get("texts", {}))
    for k in en:
        if k.startswith(("limit.", "proc.")):
            problems.append("en.json: %s is a data key (it comes from shared/limits or shared/procedures)" % k)
    dkeys = data_keys()
    en_all = dict(dkeys)
    en_all.update(en)

    # ---- UI keys
    used, lits = used_ui_keys(set(en))
    for k, where in sorted(used.items()):
        if k not in en_all:
            problems.append("missing in en.json: %s (%s)" % (k, os.path.relpath(where, SW)))
    used.update(lits)
    for k in sorted(en):
        if not k.startswith(DATA_PREFIXES) and k not in used:
            problems.append("unused key in en.json: %s" % k)

    # ---- core texts
    found = harvest()
    core = {canon(v): k for k, v in en.items() if k.startswith("core.") and isinstance(v, str)}
    missing_core = {c: v for c, v in found.items() if c not in core and c not in {canon(x) for x in dkeys.values()}}
    for c, (t, where) in sorted(missing_core.items(), key=lambda x: x[1][1]):
        problems.append("no core.* key for %r (%s)" % (t, where))
    for c, k in sorted(core.items(), key=lambda x: x[1]):
        if c not in found and not k.startswith("core.fmt."):
            problems.append("core key %s matches no text of afecore any more: %r" % (k, en[k]))
    if "--harvest" in argv:
        used_slugs = set(en)
        print("{")
        for c, (t, where) in sorted(missing_core.items(), key=lambda x: x[1][1]):
            slug = re.sub(r"[^a-z0-9]+", "_", PH_RE.sub("", t).lower()).strip("_")[:40].strip("_") or "text"
            key = "core." + slug
            n = 2
            while key in used_slugs:
                key = "core.%s_%d" % (slug, n)
                n += 1
            used_slugs.add(key)
            print('  %s: %s,   // %s' % (json.dumps(key), json.dumps(t, ensure_ascii=False), where))
        print("}")
        return 0

    # ---- other languages
    for code, d in sorted(langs.items()):
        if code == "en":
            continue
        tx = d.get("texts", {})
        forms = PLURAL_FORMS.get(d.get("plural", code), {"other"})
        for k in sorted(en_all):
            if k not in tx:
                problems.append("%s.json: missing %s" % (code, k))
        for k in sorted(tx):
            if k not in en_all:
                problems.append("%s.json: %s is not in English" % (code, k))
                continue
            a, b = placeholders(en_all[k]), placeholders(tx[k])
            if a != b:
                problems.append("%s.json: %s placeholders %s, English has %s" % (code, k, sorted(b), sorted(a)))
            if isinstance(tx[k], dict):
                bad = set(tx[k]) - forms
                if bad or "other" not in tx[k] and not (forms - {"other"}) <= set(tx[k]):
                    problems.append("%s.json: %s plural forms %s (rule %s: %s)" % (code, k, sorted(tx[k]), d.get("plural"), sorted(forms)))
            elif isinstance(en_all[k], dict):
                problems.append("%s.json: %s must have plural forms like English" % (code, k))

    # ---- help pages
    def pages(code):
        return {os.path.basename(p) for p in glob.glob(os.path.join(LANG, code, "help", "*.md"))}
    en_pages = pages("en")
    if not en_pages:
        problems.append("no English help pages in shared/lang/en/help")
    for code in langs:
        for p in glob.glob(os.path.join(LANG, code, "help", "*.md")):
            try:
                open(p, "rb").read().decode("utf-8")
            except UnicodeDecodeError as e:
                problems.append("%s: not UTF-8 (%s)" % (p, e))
        if code != "en":
            for p in sorted(en_pages - pages(code)):
                problems.append("%s: help page %s missing" % (code, p))
            for p in sorted(pages(code) - en_pages):
                problems.append("%s: help page %s has no English original" % (code, p))

    if problems:
        for p in problems[:300]:
            print(p)
        if len(problems) > 300:
            print("... %d more" % (len(problems) - 300))
        print("LANG CHECK FAILED (%d problems)" % len(problems))
        return 1
    print("LANG CHECK PASSED (%s; %d UI keys, %d data keys, %d core texts, %d help pages)"
          % (", ".join(sorted(langs)), sum(1 for k in en if not k.startswith(DATA_PREFIXES)), len(dkeys),
             len(found), len(en_pages)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
