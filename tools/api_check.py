#!/usr/bin/env python3
"""Lists the public members of `context` (and its host and debug accessors)
and the public structs of the fragments, and checks that each name appears in
the documentation file (CLAUDE.md by default).

usage: tools/api_check.py [DOC] [--list]
Exit code 1 when a name is missing.
"""
import os
import re
import sys

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
fragments = os.path.join(root, "fragments")


def strip(text):
  text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
  text = re.sub(r'"(\\.|[^"\\\n])*"', '""', text)
  text = re.sub(r"//[^\n]*", "", text)
  return text


def class_body(text, header):
  start = text.find(header)
  if start < 0:
    return ""
  open_at = text.index("{", start)
  depth = 0
  for i in range(open_at, len(text)):
    if text[i] == "{":
      depth += 1
    elif text[i] == "}":
      depth -= 1
      if depth == 0:
        return text[open_at + 1 : i]
  return ""


def public_functions(body):
  names = set()
  access = "private"
  depth = 0
  for line in body.split("\n"):
    if depth == 0:
      stripped = line.strip()
      if stripped in ("public:", "private:", "protected:"):
        access = stripped[:-1]
      elif access == "public":
        m = re.match(r"^\s*(?:template\s*<[^>]*>\s*)?(?:\[\[nodiscard\]\]\s*)?(?:[\w:<>,\*&\s]+?\s+)?([a-z]\w*)\s*\(", line)
        if m and m.group(1) not in ("if", "for", "while", "return", "switch", "operator", "static_assert"):
          names.add(m.group(1))
    depth += line.count("{") - line.count("}")
  return names


def namespaced_structs(text):
  names = set()
  depth = 0
  detail_depth = []
  for line in text.split("\n"):
    m = re.match(r"^namespace\s+detail\s*\{", line)
    if m:
      detail_depth.append(depth)
    if not detail_depth:
      m = re.match(r"^\s*(?:struct|class|enum class|enum)\s+([a-z]\w*)\b(?!\s*;)", line)
      if m and depth <= 1:
        names.add(m.group(1))
    depth += line.count("{") - line.count("}")
    if detail_depth and depth <= detail_depth[-1]:
      detail_depth.pop()
  return names


def main():
  args = [a for a in sys.argv[1:] if not a.startswith("--")]
  doc_path = args[0] if args else os.path.join(root, "CLAUDE.md")
  with open(doc_path, encoding="utf-8") as f:
    doc = f.read()
  with open(os.path.join(fragments, "context.hpp"), encoding="utf-8") as f:
    ctx = strip(f.read())
  groups = {}
  groups["context"] = public_functions(class_body(ctx, "class context {"))
  groups["context::host_access"] = public_functions(class_body(ctx, "class host_access {"))
  groups["context::debug_access"] = public_functions(class_body(ctx, "class debug_access {"))
  structs = set()
  for name in sorted(os.listdir(fragments)):
    if name.endswith(".hpp") and name != "shaders.hpp":
      with open(os.path.join(fragments, name), encoding="utf-8") as f:
        structs |= namespaced_structs(strip(f.read()))
  groups["types"] = structs
  missing = 0
  for group, names in groups.items():
    absent = sorted(n for n in names if not re.search(r"\b" + re.escape(n) + r"\b", doc))
    print(f"{group}: {len(names)} names, {len(absent)} missing")
    for n in absent:
      print("  " + n)
    missing += len(absent)
  if "--list" in sys.argv:
    for group, names in groups.items():
      print(group + ": " + " ".join(sorted(names)))
  return 1 if missing else 0


if __name__ == "__main__":
  sys.exit(main())
