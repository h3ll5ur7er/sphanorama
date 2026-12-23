#!/usr/bin/env python3
"""Fail the build on a call edge the architecture forbids.

The layer rules in docs/03-architecture.md §3.3 are only real if something checks them, so this
walks the include graph and rejects any edge the matrix below disallows. It works at contract
granularity, which is why contracts are one interface per header: at aggregate-header granularity
a manager calling another manager is indistinguishable from a manager implementing its own
interface.

Usage:  uv run tools/layer_check.py [repo_root]
"""
from __future__ import annotations

import re
import sys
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

# Source roots that are not layered by directory: everything under them is one layer.
FLAT_ROOTS = {
    "bridge": "client",
    "shell/src/clients": "client",
}

# Test trees are not layer-checked: a test may reach for whatever it needs to set up a scenario.
EXCLUDED_PREFIXES = ("bridge/test",)

# Exempt, because choosing the implementation of each contract means naming every concrete type
# (ADR 0014). Exact paths, so the exemption cannot widen to the code around it.
COMPOSITION_ROOTS = ("bridge/runtime.h", "bridge/runtime.cpp")

SOURCE_ROOTS = ("core/src", "contracts/cpp", "bridge", "shell/src")
SOURCE_SUFFIXES = (".h", ".hh", ".hpp", ".hxx", ".inl", ".ipp", ".tpp", ".inc",
                   ".c", ".cc", ".cpp", ".cxx")

# Which layers each layer may depend on. Same-layer edges are handled separately: they are legal
# only when a component depends on itself.
ALLOWED = {
    "client":          {"manager", "shared", "utilities"},
    "manager":         {"engine", "resource_access", "shared", "utilities"},
    "engine":          {"shared", "utilities"},
    "resource_access": {"shared", "utilities"},
    "utilities":       {"shared", "utilities"},
    "shared":          {"shared"},
}

# The one sanctioned exception (docs/03 §3.3 rule 5): compute placement and pixel residency are
# properties of the device, not of the algorithm, so threading them through every engine
# signature would invert the dependency for no gain.
ENGINE_RESOURCE_EXCEPTIONS = {"compute_device_access", "frame_store_access"}

# The same argument one layer down (ADR 0021). A port that produces pixels has to put them
# somewhere, and `ICameraAccess::PeekPreviewFrame` returns a `FrameRef` — a handle into the frame
# store — so reaching it is not an implementation's choice but the contract's requirement, for
# every implementation including the fake. Where bytes live is V11's, universally.
#
# Narrow on purpose: the frame store is the only permitted target, so a port still may not reach
# any other port. It is the pixel bar in the same sense that utilities is the utility bar.
RESOURCE_ACCESS_EXCEPTIONS = {"frame_store_access"}

INCLUDE_RE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*(?:"([^"]+)"|<([^>]+)>)', re.MULTILINE)


@dataclass(frozen=True)
class Unit:
    """A file's position in the architecture: which layer it belongs to, and which component."""
    layer: str
    component: str | None

    def __str__(self) -> str:
        return f"{self.layer}:{self.component}" if self.component else self.layer


@dataclass(frozen=True)
class Violation:
    path: str
    line: int
    include: str
    source: Unit
    target: Unit | None
    reason: str

    def __str__(self) -> str:
        return f"{self.path}:{self.line}: {self.reason} — #include \"{self.include}\""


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

    for root, layer in FLAT_ROOTS.items():
        if posix.startswith(root + "/"):
            return Unit(layer, None)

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


def resolve(include: str, includer: Path, root: Path, quoted: bool) -> Path | None:
    """The repo-relative path an include names, or None for a file that is not in this repository."""
    root = root.resolve()
    for base in ((includer.parent,) if quoted else ()) + tuple(root / r for r in INCLUDE_ROOTS):
        candidate = (base / include).resolve()
        if candidate.is_file() and candidate.is_relative_to(root):
            return candidate.relative_to(root)
    return None


def check(root: Path) -> list[Violation]:
    root = Path(root)
    violations: list[Violation] = []

    for source_root in SOURCE_ROOTS:
        base = root / source_root
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if path.suffix not in SOURCE_SUFFIXES or not path.is_file():
                continue
            rel = path.relative_to(root)
            unit = classify(rel)
            if unit is None:
                continue
            text = path.read_text(errors="replace")
            for m in INCLUDE_RE.finditer(text):
                quoted = m.group(1) is not None
                include = m.group(1) or m.group(2)
                line = text.count("\n", 0, m.start()) + 1
                target_path = resolve(include, path, root, quoted)
                if target_path is None:
                    if quoted:
                        violations.append(Violation(
                            rel.as_posix(), line, include, unit, None,
                            "include does not resolve to a file in this repository"))
                    continue
                target = classify(target_path)
                if target is None:
                    if not may_hold_the_composition_root(unit, target_path):
                        violations.append(Violation(
                            rel.as_posix(), line, include, unit, None,
                            f"{unit.layer} may not include a file that is in no layer"))
                    continue
                v = judge(unit, target, rel, line, include)
                if v:
                    violations.append(v)
    return violations


def may_hold_the_composition_root(source: Unit, target: Path) -> bool:
    """The bridge's entry points own the runtime; from anywhere else it is a way into every layer."""
    return source.layer == "client" and target.as_posix() in COMPOSITION_ROOTS


def judge(source: Unit, target: Unit, rel: Path, line: int, include: str) -> Violation | None:
    if source.layer == target.layer:
        # A component may depend on itself — its own contract, its own private headers — and on
        # nothing else in its layer. This is what forbids manager-to-manager coupling.
        if source.component is None or source.component == target.component:
            return None
        if source.layer == "utilities":
            return None   # the utilities bar is a bar, not a sequence; internal reuse is fine
        if source.layer == "resource_access" and target.component in RESOURCE_ACCESS_EXCEPTIONS:
            return None
        return Violation(rel.as_posix(), line, include, source, target,
                         f"{source.layer} '{source.component}' may not depend on "
                         f"'{target.component}' in the same layer")

    if source.layer == "engine" and target.layer == "resource_access":
        if target.component in ENGINE_RESOURCE_EXCEPTIONS:
            return None
        return Violation(rel.as_posix(), line, include, source, target,
                         f"engines may use only {sorted(ENGINE_RESOURCE_EXCEPTIONS)}, "
                         f"not '{target.component}'")

    if target.layer in ALLOWED[source.layer]:
        return None

    return Violation(rel.as_posix(), line, include, source, target,
                     f"{source.layer} may not depend on {target.layer}")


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
