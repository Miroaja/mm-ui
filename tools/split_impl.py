#!/usr/bin/env python3
"""Moves function bodies out of the declarations of the fragments.

Every non-template member function that is defined in its class, and every
non-template free function, with a body longer than --min-tokens, gets its
declaration in place (default arguments stay there) and its definition in a
block that follows the class (or the declaration):

  #ifdef MM_UI_BODIES
  MM_UI_INLINE auto context::name(params) const -> ret { body }
  #endif

Run again on new code: what is split already is skipped (idempotent).
Needs libclang (python module clang.cindex) and the mm-gfx header in
build/inc. Usage: tools/split_impl.py [--dry-run] [--min-tokens N] [files]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from collections import Counter

import clang.cindex as ci
from clang.cindex import CursorKind as CK, TokenKind as TK

root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
frag_dir = os.path.join(root, "fragments")

ORDER = ("math anim input shortcut layout dock layout_save draw damage text image "
         "data_view plot context color_font stb_font hyprland shaders gfx sdl layer "
         "dnd dialog gui").split()
SKIP_FRAGMENTS = {"math", "anim", "input", "shaders"}

DRIVER = """#define MM_UI_GUI
#define MM_UI_GFX
#define MM_UI_SDL
#define MM_UI_DIALOG
#define MM_UI_STB_FONT
#define MM_UI_COLOR_FONT
#define MM_UI_HYPRLAND
#define MM_UI_LAYER
#define MM_UI_DND
#define MM_UI_HEADER_ONLY
#define MM_GFX_VULKAN
#define MM_GFX_SDL
#include <vulkan/vulkan.h>
#include <SDL3/SDL.h>
""" + "".join('#include "%s.hpp"\n' % n for n in ORDER)

TYPE_PARENTS = (CK.CLASS_DECL, CK.STRUCT_DECL, CK.UNION_DECL)
BLOCKING = (CK.CLASS_TEMPLATE, CK.CLASS_TEMPLATE_PARTIAL_SPECIALIZATION,
            CK.FUNCTION_TEMPLATE, CK.FUNCTION_DECL, CK.CXX_METHOD, CK.CONSTRUCTOR,
            CK.DESTRUCTOR, CK.LAMBDA_EXPR, CK.CONVERSION_FUNCTION)
LEADING = {"static", "virtual", "explicit", "inline", "friend"}


class edit:
    def __init__(self, start, end, text):
        self.start, self.end, self.text = start, end, text


def tok_text(t):
    return t.spelling


def depth_match(toks, i, open_s, close_s):
    d = 0
    for j in range(i, len(toks)):
        s = toks[j].spelling
        if s == open_s:
            d += 1
        elif s == close_s:
            d -= 1
            if d == 0:
                return j
    return -1


def squash(text):
    return re.sub(r"\s+", " ", text).strip()


def wrap_params(head_prefix, params, tail):
    one = head_prefix + "(" + ", ".join(params) + ")" + tail
    if len(one) <= 110 or not params:
        return one
    return head_prefix + "(\n    " + ",\n    ".join(params) + ")" + tail


FUNDAMENTAL = {"void", "bool", "int", "float", "double", "char", "unsigned", "long", "short", "signed",
               "const", "char8_t", "char16_t", "char32_t", "wchar_t", "noexcept"}


def plain_type(text):
    """True when the type names nothing that only the class scope knows."""
    rest = re.sub(r"std::\w+", " ", text)
    rest = re.sub(r"[<>,&*\s]|\d+", " ", rest)
    return all(w in FUNDAMENTAL for w in rest.split())


def qualified_chain(c):
    names = []
    p = c.semantic_parent
    while p is not None and p.kind in TYPE_PARENTS:
        names.append(p.spelling)
        p = p.semantic_parent
    return "::".join(reversed(names)), p


def ancestors_ok(c):
    p = c.semantic_parent
    while p is not None and p.kind != CK.TRANSLATION_UNIT:
        if p.kind in BLOCKING:
            return False
        if p.kind == CK.NAMESPACE and not p.spelling:
            return False
        if p.kind in TYPE_PARENTS and not p.spelling:
            return False
        p = p.semantic_parent
    return True


def outermost_class(c):
    p = c.semantic_parent
    last = None
    while p is not None and p.kind in TYPE_PARENTS:
        last = p
        p = p.semantic_parent
    return last


def expr_of(kind, rest):
    rest = rest.strip()
    if kind == "ifdef":
        return "defined(%s)" % rest
    if kind == "ifndef":
        return "!defined(%s)" % rest
    return rest


def condition_of(data, start, end):
    """The preprocessor conditions that are open at `end`, as one expression per level."""
    stack = []
    text = data[start:end].decode(errors="replace")
    for ln in text.split("\n"):
        m = re.match(r"\s*#\s*(ifdef|ifndef|if|elif|else|endif)\b(.*)$", ln)
        if not m:
            continue
        kind, rest = m.group(1), m.group(2)
        if kind in ("if", "ifdef", "ifndef"):
            stack.append([[], expr_of(kind, rest)])
        elif kind == "elif" and stack:
            stack[-1][0].append(stack[-1][1])
            stack[-1][1] = expr_of("if", rest)
        elif kind == "else" and stack:
            stack[-1][0].append(stack[-1][1])
            stack[-1][1] = None
        elif kind == "endif" and stack:
            stack.pop()
    out = []
    for prior, cur in stack:
        parts = ["!(%s)" % p for p in prior]
        if cur is not None:
            parts.append("(%s)" % cur if prior else cur)
        out.append(" && ".join(parts))
    return out


class splitter:
    def __init__(self, args):
        self.args = args
        self.files = {}
        self.edits = {}
        self.stats = Counter()
        self.skipped = []
        self.seen_class_ends = {}

    def data(self, path):
        if path not in self.files:
            with open(path, "rb") as f:
                self.files[path] = f.read()
        return self.files[path]

    def add_edit(self, path, e):
        self.edits.setdefault(path, []).append(e)

    def skip(self, c, why):
        self.stats["skip " + why] += 1
        self.skipped.append((c.location.file.name if c.location.file else "?",
                             c.location.line, c.spelling, why))

    def run(self):
        tmp = tempfile.mkdtemp()
        drv = os.path.join(tmp, "driver.cpp")
        with open(drv, "w") as f:
            f.write(DRIVER)
        index = ci.Index.create()
        res = subprocess.run(["clang++", "-print-resource-dir"], capture_output=True, text=True).stdout.strip()
        flags = ["-resource-dir=" + res, "-std=c++23", "-x", "c++", "-I" + frag_dir, "-I" + os.path.join(root, "build/inc"),
                 "-I" + os.path.join(root, "third_party/stb/..")]
        tu = index.parse(drv, args=flags, options=ci.TranslationUnit.PARSE_SKIP_FUNCTION_BODIES * 0)
        errs = [d for d in tu.diagnostics if d.severity >= 3]
        for d in errs[:10]:
            print("diagnostic:", d, file=sys.stderr)
        if errs:
            sys.exit("the fragments do not parse")
        wanted = {os.path.join(frag_dir, n + ".hpp") for n in ORDER if n not in SKIP_FRAGMENTS}
        if self.args.files:
            wanted = {os.path.abspath(f) for f in self.args.files}
        self.wanted = wanted
        self.visit(tu.cursor)
        self.apply()

    def visit(self, c):
        for ch in c.get_children():
            f = ch.location.file
            if f is None or os.path.abspath(f.name) not in self.wanted:
                continue
            k = ch.kind
            if k == CK.NAMESPACE:
                self.visit(ch)
            elif k in TYPE_PARENTS:
                if ch.is_definition():
                    self.visit_class(ch)
            elif k == CK.FUNCTION_DECL:
                if ch.is_definition():
                    self.free_function(ch)

    def visit_class(self, cls):
        if not cls.spelling or not ancestors_ok(cls) or cls.displayname != cls.spelling:
            return
        top = outermost_class(cls.get_children().__iter__().__next__()) if False else None
        for m in cls.get_children():
            k = m.kind
            if k in TYPE_PARENTS and m.is_definition():
                self.visit_class(m)
            elif k in (CK.CXX_METHOD, CK.CONSTRUCTOR, CK.DESTRUCTOR, CK.CONVERSION_FUNCTION):
                if m.is_definition() and m.lexical_parent == cls:
                    self.member(m)

    def toks(self, c):
        return list(c.get_tokens())

    def analyse(self, c):
        """Returns a dict with the pieces of the definition, or None."""
        toks = self.toks(c)
        if not toks:
            return None
        data = self.data(os.path.abspath(c.location.file.name))
        body = None
        for ch in c.get_children():
            if ch.kind == CK.COMPOUND_STMT:
                body = ch
        if body is None:
            return None
        bstart = body.extent.start.offset
        bend = body.extent.end.offset
        nloc = c.location.offset
        ni = None
        for i, t in enumerate(toks):
            if t.extent.start.offset == nloc:
                ni = i
                break
        if ni is None:
            return None
        if toks[ni].spelling == "~" and False:
            pass
        # leading specifiers and attributes
        lead = 0
        spec_removed = []
        while lead < ni:
            s = toks[lead].spelling
            if s in LEADING:
                spec_removed.append(s)
                lead += 1
            elif s == "[" and toks[lead + 1].spelling == "[":
                j = lead
                depth = 0
                while True:
                    if toks[j].spelling == "[":
                        depth += 1
                    elif toks[j].spelling == "]":
                        depth -= 1
                        if depth == 0:
                            break
                    j += 1
                lead = j + 1
            else:
                break
        before = data[max(0, toks[0].extent.start.offset - 40):toks[0].extent.start.offset].decode(errors="ignore")
        if re.search(r"template\s*<\s*>\s*(\[\[[^\]]*\]\]\s*)*$", before):
            return None
        words = {t.spelling for t in toks[:ni]}
        if words & {"constexpr", "consteval", "constinit", "friend", "template"}:
            return None
        # name tokens: from ni to the "(" of the parameters
        j = ni
        if toks[j].spelling == "operator":
            j += 1
            if toks[j].spelling == "(":
                j += 2
            while toks[j].spelling != "(":
                j += 1
        else:
            while toks[j].spelling != "(":
                j += 1
        popen = j
        pclose = depth_match(toks, popen, "(", ")")
        if pclose < 0:
            return None
        # parameters: positions of defaults
        params = []
        data = self.data(os.path.abspath(c.location.file.name))
        pstart_off = toks[popen].extent.end.offset
        pend_off = toks[pclose].extent.start.offset
        parm_cursors = [ch for ch in c.get_children() if ch.kind == CK.PARM_DECL]
        for pc in parm_cursors:
            s_off = pc.extent.start.offset
            e_off = pc.extent.end.offset
            ptoks = self.toks(pc)
            cut = None
            depth = 0
            for t in ptoks:
                sp = t.spelling
                if sp in "([{" and sp:
                    depth += 1
                elif sp in ")]}" and sp:
                    depth -= 1
                elif sp == "=" and depth == 0:
                    cut = t.extent.start.offset
                    break
            text = data[s_off:(cut if cut is not None else e_off)].decode()
            params.append(squash(text))
        # after the parameters
        k = pclose + 1
        quals = []
        trailing = None
        init_off = None
        depth = 0
        while k < len(toks):
            t = toks[k]
            s = t.spelling
            if t.extent.start.offset >= bstart:
                break
            if s == "(":
                m = depth_match(toks, k, "(", ")")
                quals.append(squash(data[t.extent.start.offset:toks[m].extent.end.offset].decode()))
                k = m + 1
                continue
            if s == ":":
                init_off = t.extent.start.offset
                break
            if s == "->":
                trailing = squash(data[toks[k + 1].extent.start.offset:self._until(toks, k + 1, bstart, data)].decode())
                break
            if s in ("override", "final"):
                k += 1
                continue
            if s == "requires" or s == "try":
                return None
            quals.append(s)
            k += 1
        # init list
        init_text = ""
        if init_off is not None:
            init_text = squash(data[init_off:bstart].decode())
        # name text
        name_text = squash(data[toks[ni].extent.start.offset:toks[popen].extent.start.offset].decode())
        ret_text = None
        if c.kind == CK.CXX_METHOD or c.kind == CK.FUNCTION_DECL:
            rtoks = toks[lead:ni]
            if rtoks:
                ret_text = squash(data[rtoks[0].extent.start.offset:rtoks[-1].extent.end.offset].decode())
        decl_start = toks[0].extent.start.offset
        # tokens in the body
        nbody = sum(1 for t in toks if t.extent.start.offset >= bstart)
        if init_off is not None:
            nbody += sum(1 for t in toks if init_off <= t.extent.start.offset < bstart)
        body_text = data[bstart:bend].decode()
        if 'R"' in body_text:
            return None
        for t in toks:
            if t.kind == TK.LITERAL and "\n" in data[t.extent.start.offset:t.extent.end.offset].decode():
                return None
        # declaration text: from decl_start to the end of the qualifiers (before init list/body)
        decl_end = init_off if init_off is not None else bstart
        decl_text = data[decl_start:decl_end].decode().rstrip()
        return dict(decl_start=decl_start, decl_end=decl_end, bend=bend, decl_text=decl_text,
                    params=params, quals=quals, trailing=trailing, init=init_text,
                    name=name_text, ret=ret_text, nbody=nbody, body=body_text,
                    col=self.line_indent(data, decl_start) + 1, spec=spec_removed, lead=lead,
                    path=os.path.abspath(c.location.file.name), cursor=c)

    def _until(self, toks, k, bstart, data):
        j = k
        end = toks[k].extent.end.offset
        while j < len(toks) and toks[j].extent.start.offset < bstart:
            if toks[j].spelling == ":" and False:
                break
            end = toks[j].extent.end.offset
            j += 1
        # a constructor init list cannot follow a trailing return type
        return end

    def line_indent(self, data, off):
        b = data.rfind(b"\n", 0, off) + 1
        n = 0
        while data[b + n:b + n + 1] == b" ":
            n += 1
        return n

    def dedent(self, body, col):
        lines = body.split("\n")
        out = [lines[0]]
        n = col - 1
        for ln in lines[1:]:
            i = 0
            while i < n and i < len(ln) and ln[i] == " ":
                i += 1
            out.append(ln[i:])
        return "\n".join(out)

    def definition(self, a, qual, member):
        quals = " ".join(a["quals"])
        quals = (" " + quals) if quals else ""
        name = (qual + "::" + a["name"]) if qual else a["name"]
        body = self.dedent(a["body"], a["col"])
        ctor = a["ret"] is None
        if ctor:
            head = wrap_params("MM_UI_INLINE " + name, a["params"], quals)
            init = (" " + a["init"]) if a["init"] else ""
            return head + init + " " + body
        if member:
            if a["trailing"] is not None:
                ret = a["trailing"]
            else:
                ret = a["ret"]
            if a["trailing"] is None and plain_type(ret):
                head = wrap_params("MM_UI_INLINE " + ret + " " + name, a["params"], quals)
            else:
                head = wrap_params("MM_UI_INLINE auto " + name, a["params"], quals + " -> " + ret)
        else:
            head = wrap_params("MM_UI_INLINE " + a["ret"] + " " + name, a["params"], quals)
            if a["trailing"] is not None:
                head = wrap_params("MM_UI_INLINE auto " + name, a["params"], quals + " -> " + a["trailing"])
        return head + " " + body

    def small(self, a):
        return a["nbody"] < self.args.min_tokens

    def deduced(self, a):
        r = a["trailing"] if a["trailing"] is not None else a["ret"]
        if r is None:
            return False
        return bool(re.search(r"\bauto\b", r)) and a["trailing"] is None

    def common_checks(self, c, a):
        if a is None:
            self.skip(c, "unsupported form")
            return False
        if self.small(a) and not re.search(self.args.always, a["trailing"] or a["ret"] or ""):
            self.stats["inline small"] += 1
            return False
        if self.deduced(a):
            self.skip(c, "deduced return")
            return False
        if "noinline" in self.attr_text(c, a) or "always_inline" in self.attr_text(c, a):
            self.skip(c, "attribute")
            return False
        if c.spelling in self.args.keep:
            self.stats["inline kept by name"] += 1
            return False
        return True

    def attr_text(self, c, a):
        data = self.data(a["path"])
        return data[a["decl_start"]:a["decl_end"]].decode()

    def member(self, m):
        if not ancestors_ok(m):
            return
        a = self.analyse(m)
        if not self.common_checks(m, a):
            return
        cls = m.lexical_parent
        qual, _ = qualified_chain(m)
        top = outermost_class(m)
        text = self.decl_for_class(a)
        self.add_edit(a["path"], edit(a["decl_start"], a["bend"], text))
        defn = self.definition(a, qual, True)
        conds = condition_of(self.data(a["path"]), top.extent.start.offset, a["decl_start"])
        if conds:
            defn = "".join("#if %s\n" % c for c in conds) + defn + "\n" + "#endif\n" * len(conds)
            defn = defn.rstrip("\n")
        key = (a["path"], top.hash)
        self.seen_class_ends.setdefault(key, (top, []))[1].append(defn)
        self.stats["moved member"] += 1

    def decl_for_class(self, a):
        # the declaration as written, with the body removed
        return a["decl_text"] + ";"

    def free_function(self, f):
        if not ancestors_ok(f):
            return
        a = self.analyse(f)
        if a is None:
            self.skip(f, "unsupported form")
            return
        data = self.data(a["path"])
        first = data[a["decl_start"]:a["decl_start"] + 12].decode(errors="ignore")
        if first.startswith("MM_UI_INLINE"):
            return
        if "static" in a["spec"]:
            self.skip(f, "static free function")
            return
        if not self.common_checks(f, a):
            return
        if f.spelling == "main":
            return
        # declaration: original text without inline, plus MM_UI_INLINE
        text = a["decl_text"]
        text = re.sub(r"^(\[\[[^\]]*\]\]\s*)*", lambda m: m.group(0), text)
        text = re.sub(r"\binline\b\s*", "", text, count=1)
        decl = "MM_UI_INLINE " + text.lstrip() + ";"
        defn = self.definition(a, "", False)
        block = decl + "\n#ifdef MM_UI_BODIES\n" + defn + "\n#endif"
        self.add_edit(a["path"], edit(a["decl_start"], a["bend"], block))
        self.stats["moved free"] += 1

    def apply(self):
        # class blocks
        for (path, _), (top, defs) in self.seen_class_ends.items():
            data = self.data(path)
            end = top.extent.end.offset
            i = end
            while data[i:i + 1] in (b" ", b"\t"):
                i += 1
            if data[i:i + 1] != b";":
                print("class end is not ';':", top.spelling, file=sys.stderr)
                continue
            i += 1
            block = "\n\n#ifdef MM_UI_BODIES\n" + "\n\n".join(defs) + "\n#endif"
            # a macro that the class undefines is needed by the moved bodies: undefine it later
            body_text = data[top.extent.start.offset:end]
            for um in re.finditer(rb"^#undef (\w+)[ \t]*\n", body_text, re.M):
                s0 = top.extent.start.offset + um.start()
                if any(e.start <= s0 < e.end for e in self.edits.get(path, [])):
                    continue
                self.add_edit(path, edit(s0, s0 + len(um.group(0)), ""))
                block += "\n#undef " + um.group(1).decode()
            self.add_edit(path, edit(i, i, block))
        total = Counter()
        for path, es in self.edits.items():
            es.sort(key=lambda e: (e.start, e.end))
            for a, b in zip(es, es[1:]):
                if b.start < a.end:
                    sys.exit("overlapping edits in %s at %d" % (path, b.start))
            data = self.data(path)
            out = []
            pos = 0
            for e in es:
                out.append(data[pos:e.start])
                out.append(e.text.encode())
                pos = e.end
            out.append(data[pos:])
            if not self.args.dry_run:
                with open(path, "wb") as f:
                    f.write(b"".join(out))
            total[os.path.basename(path)] += len(es)
        for k, v in sorted(self.stats.items()):
            print("%-28s %d" % (k, v))
        for k, v in sorted(total.items()):
            print("  edits in %-20s %d" % (k, v))
        if self.args.verbose:
            for s in self.skipped:
                print("skipped %s:%d %s (%s)" % s)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--min-tokens", type=int, default=12)
    ap.add_argument("--always", default=r"std::span\s*<",
                    help="a return type that moves the function even when it is small (the implicit conversion is slow to parse)")
    ap.add_argument("--keep", nargs="*", default=[], help="function names that stay inline")
    ap.add_argument("files", nargs="*")
    args = ap.parse_args()
    splitter(args).run()


main()
