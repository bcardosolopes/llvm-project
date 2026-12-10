#!/usr/bin/env fbpython
"""Count the bare use queries and symbol-use walks in the ClangIR transforms.

With -g, `cir.debug.value` and `cir.debug.declare` are ordinary users of the
values they describe. A transform that decides from `use_empty()`,
`hasOneUse()`, `getUsers()` or a use count sees them, so -g can change the
code it makes. A new query must skip debug users, or say on its line, after
`// debug-uses:`, why no debug op can use the value there.

Debug information also names functions: a subprogram's linkage name is the
function's own name. A transform that finds the uses of a symbol by walking
attributes for strings (an `AttrTypeWalker`, or a `walk` or `addWalk` over
`StringAttr`, or over `Attribute` in code that tests for `StringAttr`), or
through the `SymbolTable` use queries, must skip debug-information
attributes (`DINodeAttr`). Such a walk does not count when the function (or
the class) it is in names `DINodeAttr`, for example registering a walk that
skips it, or when its line carries the annotation. cir-structured-ipsccp
counted every function with recorded debug information as used, and -g
kept its arguments.

With --shape it counts instead the region-shape, adjacency and op-count
queries (`getOps().size()`, `getNextNode()`, `getPrevNode()`,
`hasSingleElement(`, a block's `empty()`, `front().front()`, ...): with -g a
debug op is an op in its block, so a pass that asks what the next op is,
whether a block is empty, or how many ops a region holds, sees it. A new
such query must skip debug ops (`cir::isDebugOp`), or say on its line,
after `// debug-ops:`, why a debug op cannot be there or does not count.

usage: check_debug_uses.py [--shape] <transforms dir> <baseline file> [--write]

The baseline holds the unannotated queries each file had when the check was
added. A file above its baseline fails, and the failure lists each of its
unannotated sites (file:line) and the baseline line that would accept them,
so that a rebaseline after a port takes minutes; below it, the baseline can
be lowered (--write rewrites it from the sources).
"""

import os
import re
import sys

QUERY = re.compile(
    r"(?:\.|->)(use_empty|hasOneUse|getUsers|user_begin|user_end|getUses|"
    r"use_begin|use_end|hasNUses|hasNUsesOrMore|getNumUses)\("
)
# A walk's lambda may start on the next line: these run over a whole block.
WALK = r"(?:\.walk(?:\s*<[^>()]*>)?|addWalk)\(\s*\[[^\]]*\]\s*\(\s*(?:const\s+)?(?:mlir::)?"
SYMBOL_WALK = re.compile(
    r"\bAttrTypeWalker\s+\w+|"
    r"SymbolTable::(?:getSymbolUses|symbolKnownUseEmpty|walkSymbolUses|"
    r"replaceAllSymbolUses)\(|" + WALK + r"StringAttr\b"
)
ATTRIBUTE_WALK = re.compile(WALK + r"Attribute\b")
ANNOTATION = "// debug-uses:"
SHAPE = re.compile(
    r"getOps\(\)\.size\(\)|getOperations\(\)\.size\(\)|\bgetNextNode\(\)|"
    r"\bgetPrevNode\(\)|hasSingleElement\(|without_terminator\(\)\.empty\(\)|"
    r"\b\w*(?:[bB]lock|blk|bb|[bB]ody|[eE]ntry)\w*(?:\(\))?(?:\.|->)empty\(\)|"
    r"\.front\(\)\.(?:front|back|getTerminator)\(\)"
)
SHAPE_ANNOTATION = "// debug-ops:"
# Comments, string and character literals, and preprocessor lines, blanked
# to spaces of the same length so that offsets and line numbers stay.
NOT_CODE = re.compile(
    r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|^[ \t]*#[^\n]*',
    re.S | re.M,
)
CONTAINER = re.compile(r'(?:\bnamespace\b[^;{}]*|\bextern\s+"C"\s*)$')


def blank(text: str) -> str:
    return NOT_CODE.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


def blocks(code: str) -> list[tuple[int, int]]:
    """The outermost braced blocks that are not namespaces: functions, and
    classes with their methods."""
    spans, stack, last = [], [], 0
    for i, c in enumerate(code):
        if c == "{":
            header = code[last:i].strip()
            container = bool(CONTAINER.search(header)) and all(k for _, k in stack)
            stack.append((i, container))
            last = i + 1
        elif c == "}":
            if stack:
                start, container = stack.pop()
                if not container and all(k for _, k in stack):
                    spans.append((start, i + 1))
            last = i + 1
        elif c == ";":
            last = i + 1
    return spans


def walk_lines(text: str) -> list[int]:
    """The 0-based line of each unannotated symbol-use walk."""
    code = blank(text)
    lines = text.split("\n")
    annotated = {i for i, line in enumerate(lines) if ANNOTATION in line}
    found_lines = []
    for start, end in blocks(code):
        body = code[start:end]
        if "DINodeAttr" in body:
            continue
        found = list(SYMBOL_WALK.finditer(body))
        if "StringAttr" in body:
            found += list(ATTRIBUTE_WALK.finditer(body))
        for m in found:
            line = code.count("\n", 0, start + m.start())
            if line not in annotated:
                found_lines.append(line)
    return found_lines


def shape_sites(path: str) -> list[tuple[int, str]]:
    """Each unannotated shape query: (1-based line, text), one per query."""
    with open(path, encoding="utf-8") as f:
        lines = f.read().split("\n")
    sites = []
    for i, line in enumerate(lines):
        if SHAPE_ANNOTATION not in line:
            sites += [(i + 1, line.strip())] * len(SHAPE.findall(line))
    return sites


def file_sites(path: str) -> list[tuple[int, str]]:
    """Each unannotated use query or symbol-use walk: (1-based line, text),
    one entry per query, so a line with two queries appears twice."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    lines = text.split("\n")
    sites = []
    for i, line in enumerate(lines):
        if ANNOTATION not in line:
            sites += [(i + 1, line.strip())] * len(QUERY.findall(line))
    sites += [(i + 1, lines[i].strip()) for i in walk_lines(text)]
    return sorted(sites)


def count_file(path: str) -> int:
    return len(file_sites(path))


def count_tree(root: str, sites=file_sites) -> dict[str, int]:
    counts = {}
    for dirpath, _, names in os.walk(root, followlinks=True):
        for name in names:
            if not name.endswith((".cpp", ".h")):
                continue
            path = os.path.join(dirpath, name)
            n = len(sites(path))
            if n:
                counts[os.path.relpath(path, root)] = n
    return counts


def read_baseline(path: str) -> dict[str, int]:
    baseline = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                name, n = line.rsplit(None, 1)
                baseline[name] = int(n)
    return baseline


def write_baseline(path: str, counts: dict[str, int], what: str) -> None:
    with open(path, "w", encoding="utf-8") as f:
        f.write(f"# Unannotated {what} per file; see check_debug_uses.py.\n")
        for name in sorted(counts):
            f.write(f"{name} {counts[name]}\n")


def main(argv: list[str]) -> int:
    shape = "--shape" in argv
    args = [a for a in argv[1:] if a != "--shape"]
    root, baseline_path = args[0], args[1]
    sites = shape_sites if shape else file_sites
    what = "shape queries" if shape else "use queries"
    annotation = SHAPE_ANNOTATION if shape else ANNOTATION
    advice = (
        "Skip debug ops (cir::isDebugOp), or end the line with "
        f"'{annotation} <why a debug op cannot be there or does not count>'."
        if shape
        else "Skip debug users (debug-information attributes for a symbol "
        "walk), or end the line with "
        f"'{annotation} <why no debug op uses this value>'."
    )
    counts = count_tree(root, sites)
    if "--write" in args[2:]:
        write_baseline(baseline_path, counts, what)
        return 0
    baseline = read_baseline(baseline_path)
    above = 0
    for name in sorted(set(counts) | set(baseline)):
        have, allowed = counts.get(name, 0), baseline.get(name, 0)
        if have > allowed:
            above += 1
            sys.stdout.write(
                f"ABOVE BASELINE: {name}: {have} {what}, baseline {allowed}. "
                f"{advice}\n"
            )
            for line, code in sites(os.path.join(root, name)):
                sys.stdout.write(f"  {name}:{line}: {code}\n")
            sys.stdout.write(
                f"  baseline line that accepts them, once each is reviewed: "
                f"'{name} {have}'\n"
            )
        elif have < allowed:
            sys.stdout.write(f"note: {name}: {have} < {allowed}; lower the baseline\n")
    sys.stdout.write(
        f"{sum(counts.values())} unannotated {what} in {len(counts)} files, "
        f"{above} files above their baseline\n"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
