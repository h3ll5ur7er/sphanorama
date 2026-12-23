#!/usr/bin/env python3
"""Fail the build on a call edge the architecture forbids.

The layer rules in docs/03-architecture.md §3.3 are only real if something checks them, so this
walks the C++ includes and the page's imports and rejects any edge the matrix below disallows. It
works at contract granularity, which is why contracts are one interface per header: at
aggregate-header granularity a manager calling another manager is indistinguishable from a manager
implementing its own interface.

It also refuses the browser in the core (§3.5), which is what lets managers be tested natively and
keeps the native and WebAssembly builds from drifting apart.

Usage:  uv run tools/layer_check.py [repo_root]
"""
from __future__ import annotations

import re
import sys
from collections.abc import Iterable, Iterator
from dataclasses import dataclass
from pathlib import Path

CONTRACT_ROOT = Path("contracts/cpp")
CONTRACT_PACKAGE = "sphanorama"

# The include path the build uses. A quoted include tries the includer's own directory first.
INCLUDE_ROOTS = (CONTRACT_ROOT, Path("core/src"), Path("bridge"))

# Directory name under contracts/cpp/sphanorama/ and core/src/ -> layer.
LAYER_DIRS = {
    "utilities": "utilities",
    "engines": "engine",
    "managers": "manager",
    "resource_access": "resource_access",
}

# Directory name under shell/src/ -> layer. Anything else there is shared, held to the shared rule.
PAGE_LAYER_DIRS = {
    "clients": "client",
    "access": "resource_access",
    "bridge": "bridge",
}

# Test trees are not layer-checked: a test may reach for whatever it needs to set up a scenario.
EXCLUDED_PREFIXES = ("bridge/test",)

# Exempt, because choosing the implementation of each contract means naming every concrete type
# (ADR 0014). Exact paths, so the exemption cannot widen to the code around it. The page has two
# halves to wire: its own thread, and the worker the core runs in with the stores it opens there.
COMPOSITION_ROOTS = ("bridge/runtime.h", "bridge/runtime.cpp", "shell/src/main.ts",
                     "shell/src/bridge/worker.ts", "shell/src/bridge/stores.ts")

SOURCE_ROOTS = ("core/src", "contracts/cpp", "bridge", "shell/src")
CPP_SUFFIXES = (".h", ".hh", ".hpp", ".hxx", ".inl", ".ipp", ".tpp", ".inc",
                ".c", ".cc", ".cpp", ".cxx")
PAGE_SUFFIXES = (".ts", ".tsx", ".mts", ".js", ".mjs")

# Which layers each layer may depend on. Same-layer edges are handled separately: they are legal
# only when a component depends on itself. "bridge" is the page's side of the boundary: the managers
# as a client sees them, and the messages that carry an access's values to the worker.
ALLOWED = {
    "client":          {"manager", "bridge", "shared", "utilities"},
    "bridge":          {"resource_access", "shared"},
    "manager":         {"engine", "resource_access", "shared", "utilities"},
    "engine":          {"shared", "utilities"},
    "resource_access": {"shared", "utilities"},
    "utilities":       {"shared", "utilities"},
    "shared":          {"shared"},
}

# The one resource access an engine or another port may reach (docs/03 §3.3 rules 5 and 6): where
# pixels live is a property of the device, so threading it through every signature gains nothing,
# and a port that produces pixels has to put them somewhere (ADR 0021).
FRAME_STORE = "frame_store_access"

INCLUDE_RE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*(?:"([^"]+)"|<([^>]+)>)', re.MULTILINE)
IMPORT_RE = re.compile(
    r"""(?:(?:^|;)[ \t]*(?:import|export)\b[^'"`;]*?\bfrom|(?:^|;)[ \t]*import"""
    r"""|\b(?:import|require)\s*\(|\bnew\s+URL\s*\()\s*['"`]([^'"`]+)['"`]""", re.MULTILINE)
# A string is matched so that the `//` of an address in it is not taken for a comment, and a regular
# expression, where one can stand, for the `/*` that trims slashes.
COMMENT_RE = re.compile(
    r"""('(?:\\.|[^'\\\n])*'|"(?:\\.|[^"\\\n])*"|`(?:\\.|[^`\\])*`"""
    r"""|(?:[(\[{,;:=!&|?]|\breturn\b|=>)\s*/(?![/*])(?:\\.|\[(?:\\.|[^\]\\\n])*\]|[^/\\\[\n])+/)"""
    r"""|//[^\n]*|/\*.*?\*/""", re.DOTALL)

# Everything but bridge/. A comment counts: "on Emscripten we do X" is the core reasoning about a
# platform it is not supposed to know.
NATIVE_ROOTS = ("core/src", "core/test", "contracts/cpp")
BROWSER_RE = re.compile(r"(?i:emscripten)|EM_ASM|EM_JS|__wasm\w*__")


@dataclass(frozen=True)
class Unit:
    """A file's position in the architecture: which layer it belongs to, and which component."""
    layer: str
    component: str | None


@dataclass(frozen=True)
class Violation:
    path: str
    line: int
    reason: str
    name: str

    def __str__(self) -> str:
        return f"{self.path}:{self.line}: {self.reason}: {self.name}"


def classify(rel: Path) -> Unit | None:
    """Where does this file sit in the architecture? None means 'not layered source'."""
    parts = rel.parts
    posix = rel.as_posix()

    if any(posix.startswith(prefix + "/") for prefix in EXCLUDED_PREFIXES):
        return None
    if posix in COMPOSITION_ROOTS:
        return None

    # bridge/ is a client at its root, but it also carries layered subtrees: a browser-backed
    # resource access is resource-access code that happens to need Emscripten, and bridge/ is the
    # only tree allowed to reference Emscripten. Judging it as a client would let a port call a
    # manager, which is exactly what the layer rules forbid.
    if parts[:1] == ("bridge",) and len(parts) > 2 and parts[1] in LAYER_DIRS:
        layer = LAYER_DIRS[parts[1]]
        tail = parts[2:]
        return Unit(layer, Path(tail[0]).stem if len(tail) == 1 else tail[0])

    if parts[:1] == ("bridge",):
        return Unit("client", None)

    if parts[:2] == ("shell", "src"):
        if ".test." in rel.name:
            return None
        return Unit(PAGE_LAYER_DIRS.get(parts[2], "shared"), None)
    if parts[:2] == ("contracts", "ts"):
        return Unit("shared", None)

    tail: tuple[str, ...] | None = None
    if parts[:2] == ("core", "src"):
        tail = parts[2:]
    elif parts[:3] == ("contracts", "cpp", CONTRACT_PACKAGE):
        tail = parts[3:]
    if tail is None:
        return None

    # sphanorama/types.h and the headers under types/ it gathers: pure data, no layer.
    if len(tail) == 1 or (parts[0] == "contracts" and tail[0] == "types"):
        return Unit("shared", None)

    layer = LAYER_DIRS.get(tail[0])
    if layer is None:
        return None
    # Component is the next path segment with any extension stripped, so that
    # engines/pose_engine.cpp and engines/pose_engine/detail.h are the same component.
    return Unit(layer, Path(tail[1]).stem if len(tail) == 2 else tail[1])


def resolve(name: str, bases: Iterable[Path], endings: tuple[str, ...], root: Path) -> Path | None:
    """The repo-relative path of the first file `name` finds, or None where it finds none here."""
    root = root.resolve()
    for base in bases:
        for ending in endings:
            candidate = (base / (name + ending)).resolve()
            if candidate.is_file() and candidate.is_relative_to(root):
                return candidate.relative_to(root)
    return None


def edges(path: Path, root: Path) -> Iterator[tuple[int, str, Path | None]]:
    """Each include or import that must be ours, as (line, name, target), or None for no target."""
    text = path.read_text(errors="replace")
    if path.suffix in CPP_SUFFIXES:
        roots = [root / r for r in INCLUDE_ROOTS]
        for m in INCLUDE_RE.finditer(text):
            quoted = m[1] is not None
            target = resolve(m[1] or m[2], [path.parent, *roots] if quoted else roots, ("",), root)
            if quoted or target:
                yield text.count("\n", 0, m.start()) + 1, m[1] or m[2], target
    else:
        # An apostrophe in a comment would end an import early. Blanked, so that lines keep their number.
        text = COMMENT_RE.sub(lambda m: m[1] or re.sub(r"[^\n]", " ", m[0]), text)
        for m in IMPORT_RE.finditer(text):
            if m[1].startswith("."):
                yield (text.count("\n", 0, m.start(1)) + 1, m[1],
                       resolve(m[1].split("?")[0], [path.parent],
                               ("", ".ts", ".d.ts", "/index.ts"), root))


def sources(root: Path, trees: tuple[str, ...], suffixes: tuple[str, ...]) -> Iterator[Path]:
    for tree in trees:
        for path in sorted((root / tree).rglob("*")):
            if path.suffix in suffixes and path.is_file():
                yield path


def check(root: Path) -> list[Violation]:
    root = Path(root)
    violations: list[Violation] = []

    for path in sources(root, SOURCE_ROOTS, CPP_SUFFIXES + PAGE_SUFFIXES):
        rel = path.relative_to(root)
        unit = classify(rel)
        if unit is None:
            continue
        for line, name, target in edges(path, root):
            reason = judge(rel, unit, target)
            if reason:
                violations.append(Violation(rel.as_posix(), line, reason, name))

    for path in sources(root, NATIVE_ROOTS, CPP_SUFFIXES):
        for line, text in enumerate(path.read_text(errors="replace").splitlines(), start=1):
            if BROWSER_RE.search(text):
                violations.append(Violation(path.relative_to(root).as_posix(), line,
                                            "only bridge/ may know about the browser", text.strip()))
    return violations


def judge(rel: Path, source: Unit, target_path: Path | None) -> str | None:
    """Why this edge is forbidden, or None if it is legal."""
    if target_path is None:
        return "does not resolve to a file in this repository"

    target = classify(target_path)
    if target is None:
        # The bridge's entry points own the runtime. From anywhere else it is a way into every
        # layer at once, and a file no rule reads is a way into any of them.
        if (target_path.as_posix() in COMPOSITION_ROOTS and source.layer == "client"
                and target_path.parent == rel.parent):
            return None
        return f"{source.layer} may not depend on a file that is in no layer"

    if source.layer in ("engine", "resource_access") and target.component == FRAME_STORE:
        return None

    if source.layer == target.layer:
        # A component may depend on itself — its own contract, its own private headers — and on
        # nothing else in its layer. This is what forbids manager-to-manager coupling.
        if source.component is None or source.component == target.component:
            return None
        if source.layer == "utilities":
            return None   # the utilities bar is a bar, not a sequence; internal reuse is fine
        return (f"{source.layer} '{source.component}' may not depend on '{target.component}' "
                "in the same layer")

    if target.layer in ALLOWED[source.layer]:
        return None
    return f"{source.layer} may not depend on {target.layer}"


def main(argv: list[str]) -> int:
    root = Path(argv[1]) if len(argv) > 1 else Path(__file__).resolve().parent.parent
    violations = check(root)
    if not violations:
        return 0
    print(f"{len(violations)} layer violation(s):\n", file=sys.stderr)
    for v in violations:
        print(f"  {v}", file=sys.stderr)
    print("\nSee docs/03-architecture.md §3.3. An exception is an ADR, not a comment.",
          file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
