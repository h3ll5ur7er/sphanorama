#!/usr/bin/env python3
"""Generate contracts/ts/contracts.d.ts from the C++ contract headers.

The C++ header is the IDL (ADR 0009). To make that safe, this parser accepts only a small,
declared subset of C++ and raises on anything else. Strictness is the feature: a lenient parser
would silently drop a construct it did not understand, and the mirror would drift exactly where
nobody was looking.

Usage:
  uv run tools/contract_gen.py            # rewrite the mirror
  uv run tools/contract_gen.py --check    # fail if the committed mirror is stale
"""
from __future__ import annotations

import argparse
import hashlib
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

BOUNDARY_MARKER = "@boundary"
FACADE_MARKER = "@facade"

# A marker begins a line that starts with `//`, `///` or `//!`. Anywhere else it is refused, because
# whichever way it was read, an interface would cross or not cross without a word.
MARKER_LINE_RE = re.compile(r"[/!]?\s*(?:@boundary|@facade)\b")
STRAY_MARKER_RE = re.compile(r"@(?:boundary|facade)\b")

# The scalar subset. Anything else is a hard error rather than a guess.
SCALARS = {
    "bool": "boolean",
    "double": "number",
    "float": "number",
    "int8_t": "number", "int16_t": "number", "int32_t": "number",
    "uint8_t": "number", "uint16_t": "number", "uint32_t": "number",
    # int64_t is a count or a timestamp in these contracts and stays a JS number; uint64_t is a
    # content hash, where the low 11 bits a double drops are the ones that matter, or a counter
    # compared only for equality (`CaptureRevision`, ADR 0086), kept exact so that needs no range.
    "int64_t": "number",
    "uint64_t": "bigint",
    "std::string": "string",
    "std::string_view": "string",
    "void": "void",
}

# The scalars a parameter may be declared as and decoded back into unchanged. Strings are not
# here: a `std::string_view` parameter has to be decoded into something that owns its bytes, which
# is the same reason the generator refuses one as a data member (ADR 0013).
ARITHMETIC_SCALARS = frozenset(
    name for name in SCALARS if name not in ("std::string", "std::string_view", "void"))

# The integer types whose every value is exactly a double, so a decoded number can be range-checked
# against them without the bound itself rounding. `wire::IsRepresentableInteger` refuses anything
# wider at compile time, and says why.
NARROW_INTEGERS = frozenset(
    ("bool", "int8_t", "int16_t", "int32_t", "uint8_t", "uint16_t", "uint32_t")) - {"bool"}


def _canonical_cpp(cpp: str) -> str:
    """A parameter's type without the qualifiers a caller cannot see: `const int32_t&` is int32_t."""
    return re.sub(r"\bconst\b", "", cpp).strip().rstrip("&").strip()


# The value types come first, in the order `types.h` includes them; then the interfaces.
TYPES_UMBRELLA = "types.h"
TYPES_INCLUDE_RE = re.compile(r'^#include "sphanorama/(types/[^"]+)"', re.M)

INTERFACES_IN_ORDER = (
    "managers/capture_session_manager.h",
    "managers/panorama_build_manager.h",
    "managers/project_manager.h",
    "resource_access/camera_access.h",
    "resource_access/motion_sensor_access.h",
    "resource_access/project_store_access.h",
    "resource_access/image_codec_access.h",
    "resource_access/export_access.h",
)


class ContractSyntaxError(Exception):
    """The header contains something outside the subset the mirror can represent."""


@dataclass
class _Place:
    """The line being read, which is what a refusal has to name."""
    header: str
    line: int = 0

    def __str__(self) -> str:
        return f"{self.header}:{self.line}"


@dataclass
class IdAlias:
    name: str
    doc: list[str] = field(default_factory=list)


@dataclass
class Enum:
    name: str
    members: list[str]
    doc: list[str] = field(default_factory=list)


@dataclass
class Field:
    """A struct member, kept in both languages.

    The C++ type is not recoverable from the mirror's: every width of integer maps onto `number`.
    A decoder written from the mirror therefore has to cast a double back down, and
    `static_cast<int32_t>` of a NaN or a 1e300 is undefined — the same reason `Param` carries one.
    """
    name: str
    type: str
    cpp: str = "double"
    doc: list[str] = field(default_factory=list)
    place: str = ""


@dataclass
class Struct:
    name: str
    fields: list[Field]
    doc: list[str] = field(default_factory=list)


@dataclass(frozen=True)
class Param:
    """A method parameter, kept in both languages.

    The mirror needs the TypeScript type and the dispatcher needs the C++ one, and they are not
    recoverable from each other: every width of integer maps onto `number`, so a parameter
    decoded back from the mirror's type would hand an `int32_t` method a `double`. That is a
    narrowing the core refuses to compile, which made an ordinary contract — a pixel count, a
    tile index — impossible to cross for no reason anybody had chosen.
    """
    name: str
    ts: str
    cpp: str
    place: str = ""


@dataclass
class Method:
    name: str
    params: list[Param]
    returns: str
    doc: list[str] = field(default_factory=list)


@dataclass
class Interface:
    name: str
    methods: list[Method]
    doc: list[str] = field(default_factory=list)
    # True when the client calls into this interface. Resource accesses are mirrored but not
    # dispatched: the browser implements them, so the call goes the other way.
    facade: bool = False


@dataclass
class Module:
    declarations: list[object] = field(default_factory=list)
    # The text of the functions the core calls in the page, for `contract_fingerprint`.
    host_calls: str = ""


# ---------------------------------------------------------------------------- type mapping

def map_type(cpp: str, context: str, as_return: bool = False) -> str:
    """C++ type -> TypeScript type. Raises on anything outside the subset.

    `as_return` distinguishes the two meanings of Status: a method returning Status is reporting
    success or failure, which is Result<void> on the wire, while a *field* of type Status is a
    status value carried inside a message. Conflating them silently drops the field.
    """
    t = cpp.strip()
    t = re.sub(r"\bconst\b", "", t).strip()
    t = t.rstrip("&").strip()

    if "*" in t:
        raise ContractSyntaxError(f"{context}: pointers are not part of the contract subset: {cpp!r}")

    m = re.fullmatch(r"(?:std::)?(?:vector|span)<(.+)>", t)
    if m:
        inner = m.group(1).strip()
        # A byte sequence is a binary payload on both sides. Mirroring it as number[] would box
        # one JS value per byte for something that is already a buffer.
        if inner == "uint8_t":
            return "Uint8Array"
        return map_type(inner, context) + "[]"

    m = re.fullmatch(r"Result<(.+)>", t)
    if m:
        return f"Result<{map_type(m.group(1), context)}>"

    if t == "Status":
        return "Result<void>" if as_return else "Status"

    if t in SCALARS:
        return SCALARS[t]

    # A bare identifier is a type declared elsewhere in the contracts; the TypeScript compiler
    # catches a name that does not resolve, so we do not need a symbol table here.
    if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", t):
        return t

    raise ContractSyntaxError(f"{context}: cannot map type {cpp!r} into the mirror")


# ---------------------------------------------------------------------------------- parsing

DOC_RE = re.compile(r"^\s*//\s?(.*)$")
ID_RE = re.compile(r"^\s*using\s+(\w+)\s*=\s*Id<\w+>\s*;")
ENUM_RE = re.compile(r"^\s*enum\s+class\s+(\w+)\s*(?::\s*\w+\s*)?\{")
STRUCT_RE = re.compile(r"^\s*struct\s+(\w+)\s*\{")
TYPE_RE = re.compile(r"^\s*(?:struct|enum|class|union)\b")
CLASS_RE = re.compile(r"^\s*class\s+(\w+)\s*\{")
METHOD_RE = re.compile(r"^\s*virtual\s+(.+?)\s+(\w+)\s*\((.*?)\)\s*(?:const\s*)?=\s*0\s*;")

# Lines inside a declaration body that carry no contract meaning.
SKIPPABLE = re.compile(
    r"^\s*(public:|private:|protected:|virtual\s+~\w+\(\)\s*=\s*default;|//|$|\})")


def _collect_doc(pending: list[str]) -> list[str]:
    return [line for line in pending if line.strip() and not MARKER_LINE_RE.match(line)]


def _markers(pending: list[str]) -> set[str]:
    return {marker for line in pending if MARKER_LINE_RE.match(line)
            for marker in (BOUNDARY_MARKER, FACADE_MARKER) if marker in line}


def parse(text: str, header: str = "header") -> Module:
    at = _Place(header)
    try:
        return _parse(text, at)
    except ContractSyntaxError as refusal:
        raise ContractSyntaxError(f"{at}: {refusal}") from None


def _parse(text: str, at: _Place) -> Module:
    module = Module()
    lines = text.splitlines()
    i = 0
    pending: list[str] = []
    templated = False

    while i < len(lines):
        line = lines[i]
        at.line = i + 1

        if line.strip().startswith("#") or "namespace" in line:
            i += 1
            continue

        doc_match = DOC_RE.match(line)
        if STRAY_MARKER_RE.search(line) and not (
                doc_match and MARKER_LINE_RE.match(doc_match.group(1))):
            raise ContractSyntaxError(
                f"{line.strip()!r}: a marker begins its comment line, and the comment is a `//` one. "
                f"To write about one, leave out the @")
        if doc_match:
            pending.append(doc_match.group(1))
            i += 1
            continue

        markers = _markers(pending)
        if markers and not CLASS_RE.match(line):
            raise ContractSyntaxError(
                f"{' '.join(sorted(markers))} marks {(line.strip() or 'a blank line')!r}, which is "
                f"not the `class Name {{` the generator reads, so nothing would cross")

        if not line.strip():
            pending.clear()
            i += 1
            continue

        m = ID_RE.match(line)
        if m:
            module.declarations.append(IdAlias(m.group(1), _collect_doc(pending)))
            pending, i = [], i + 1
            continue

        m = ENUM_RE.match(line)
        if m:
            body, i = _read_body(lines, i)
            module.declarations.append(Enum(m.group(1), _parse_enum_members(body, m.group(1), at),
                                            _collect_doc(pending)))
            pending = []
            continue

        m = STRUCT_RE.match(line)
        if m:
            body, i = _read_body(lines, i)
            if templated:
                pending, templated = [], False
                continue
            struct = Struct(m.group(1), _parse_fields(body, m.group(1), at), _collect_doc(pending))
            if struct.fields:
                module.declarations.append(struct)
            pending = []
            continue

        m = CLASS_RE.match(line)
        if m:
            body, i = _read_body(lines, i)
            name = m.group(1)
            if markers == {FACADE_MARKER}:
                raise ContractSyntaxError(
                    f"interface {name}: {FACADE_MARKER} dispatches what {BOUNDARY_MARKER} mirrors, "
                    f"so it needs both")
            if markers:
                module.declarations.append(Interface(
                    name, _parse_methods(body, name, at), _collect_doc(pending),
                    facade=FACADE_MARKER in markers))
            pending = []
            continue

        if TYPE_RE.match(line) and not line.rstrip().endswith(";"):
            raise ContractSyntaxError(
                f"{line.strip()!r}: a type is written `struct Name {{`, `enum class Name : type {{` or "
                f"`class Name {{` on one line, and an attribute goes on a forward declaration")

        # Templates, macros, free functions: not part of the mirror, and not an error either —
        # they are C++ implementation detail that never crosses the boundary.
        templated = line.lstrip().startswith("template")
        pending = []
        i += 1

    return module


def _split_comment(line: str) -> tuple[str, str]:
    """A line's code, and its `//` comment. The one place that says where code stops: three
    readers each said it their own way, and the method reader did not say it at all, so a comment
    on one method hid its `;` and the next method was read into the same declaration and lost."""
    code, _, comment = line.partition("//")
    return code, comment


def _read_body(lines: list[str], start: int) -> tuple[str, int]:
    """Return the text between the braces opening on `start`, and the index just past them.

    Braces are counted in code only. Prose may name one, and counted as code a `}` in a comment
    ended the struct early: every field after it went missing from the mirror and both codecs, and
    nothing refused. Comments inside the body are kept, since they are the fields' docs.
    """
    depth = 0
    opened = False
    body: list[str] = []
    i = start
    while i < len(lines):
        line = lines[i]
        i += 1
        code_length = len(_split_comment(line)[0])
        begin = 0 if opened else None
        end = None
        for at in range(code_length):
            if line[at] == "{":
                if not opened:
                    opened, begin = True, at + 1
                depth += 1
            elif line[at] == "}":
                depth -= 1
                if opened and depth == 0:
                    end = at
                    break
        if begin is None:
            continue
        body.append(line[begin:end])
        if end is not None:
            break
    return "\n".join(body), i


def _parse_enum_members(body: str, name: str, at: _Place) -> list[str]:
    members: list[str] = []
    first = at.line
    # Comments are cut per line, so that a trailing one cannot swallow the members after it.
    for index, line in enumerate(body.splitlines()):
        at.line = first + index
        for item in (piece.strip() for piece in _split_comment(line)[0].split(",")):
            if not item:
                continue
            m = re.fullmatch(r"(\w+)(?:\s*=\s*(.+))?", item)
            if not m:
                raise ContractSyntaxError(f"enum {name}: cannot parse member {item!r}")
            # C++ sends the value and TypeScript reads an index into this list, so any other value
            # would arrive as another member's name, or as none.
            if m.group(2) not in (None, str(len(members))):
                raise ContractSyntaxError(
                    f"enum {name}: {item!r} is member {len(members)}, and a value other than that "
                    f"would cross as the wrong name")
            members.append(m.group(1))
    return members


FUNCTION_MEMBER_RE = re.compile(r"^[\w:<>,\s*&~]*\w\s*\(.*\)")


def _split_type_and_declarators(decl: str) -> tuple[str, str] | None:
    """Split "std::span<const Candidate> siblings" into its type and its declarator list.

    A regex cannot do this: the type may itself contain spaces inside angle brackets, and a
    lazy match would cut "std::span<const" off as the type. The boundary is the first space at
    bracket depth zero.
    """
    depth = 0
    for index, ch in enumerate(decl):
        if ch == "<":
            depth += 1
        elif ch == ">":
            depth -= 1
        elif ch.isspace() and depth == 0:
            cpp_type, declarators = decl[:index].strip(), decl[index + 1:].strip()
            if not cpp_type or not declarators:
                return None
            return cpp_type, declarators
    return None


def _split_top_level_commas(declarators: str) -> list[str]:
    """`x = 0, y{1}` is two declarators and `rotation{0, 0, 0, 0}` is one."""
    pieces, depth, start = [], 0, 0
    for index, ch in enumerate(declarators):
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
        elif ch == "," and depth == 0:
            pieces.append(declarators[start:index])
            start = index + 1
    pieces.append(declarators[start:])
    return pieces


def _parse_fields(body: str, name: str, at: _Place) -> list[Field]:
    fields: list[Field] = []
    pending: list[str] = []
    first = at.line

    for index, raw in enumerate(body.splitlines()):
        at.line = first + index
        line = raw.strip()
        if not line:
            pending.clear()
            continue
        doc = DOC_RE.match(raw)
        if doc:
            pending.append(doc.group(1))
            continue
        if line in ("public:", "private:", "protected:"):
            continue

        # A value type may carry a small helper (Status::ok(), Id::valid()). Those are C++
        # convenience with no data to mirror, and they are recognised by their parentheses —
        # a data member never has any. Anything else still raises.
        if FUNCTION_MEMBER_RE.match(line):
            continue

        # A trailing comment documents the field it sits on; strip it before checking the
        # statement terminator, or a documented field looks unterminated.
        code, trailing = _split_comment(line)
        code = code.strip()
        if trailing.strip():
            pending = pending + [trailing.strip()]

        if not code.endswith(";"):
            raise ContractSyntaxError(f"struct {name}: cannot parse {line!r}")

        # One line may hold several declarations, as single-line value types do.
        for decl in (d.strip() for d in code.split(";")):
            if not decl:
                continue
            split = _split_type_and_declarators(decl)
            if split is None:
                raise ContractSyntaxError(f"struct {name}: cannot parse field {decl!r}")
            cpp_type, declarators = split

            if re.search(r"\bstd::string_view\b", cpp_type):
                raise ContractSyntaxError(
                    f"struct {name}: std::string_view cannot be a data member — decoding one "
                    f"would leave it pointing at a temporary. Use std::string.")

            for declarator in _split_top_level_commas(declarators):
                piece = re.split(r"[={]", declarator, maxsplit=1)[0].strip()
                if not re.fullmatch(r"\w+", piece):
                    raise ContractSyntaxError(
                        f"struct {name}: cannot parse declarator {piece!r}")
                fields.append(Field(piece, map_type(cpp_type, f"struct {name}.{piece}"),
                                    _canonical_cpp(cpp_type), _collect_doc(pending), str(at)))
        pending = []
    return fields


def _parse_methods(body: str, name: str, at: _Place) -> list[Method]:
    methods: list[Method] = []
    pending: list[str] = []
    buffer = ""
    first = at.line

    for index, raw in enumerate(body.splitlines()):
        if not buffer:
            at.line = first + index
        code, trailing = _split_comment(raw)
        stripped = code.strip()
        doc = DOC_RE.match(raw)
        if doc and not buffer:
            pending.append(doc.group(1))
            continue
        # Inside a declaration a comment has no member of its own to document, and the mirror
        # carries doc per member (ADR 0009): refused, as it was while comments reached the matcher.
        if buffer and trailing.strip() and not stripped:
            raise ContractSyntaxError(
                f"interface {name}: a comment inside the declaration {buffer!r}")
        if not stripped:
            if not buffer:
                pending.clear()
            continue
        if not buffer and SKIPPABLE.match(stripped):
            continue

        # A declaration may span lines; accumulate until the statement terminates.
        buffer = f"{buffer} {stripped}" if buffer else stripped
        if not buffer.endswith(";"):
            if trailing.strip():
                raise ContractSyntaxError(
                    f"interface {name}: a comment inside the declaration {buffer!r}")
            continue
        # A comment trailing the line that ends a declaration is its doc, as a field's is.
        if trailing.strip():
            pending = pending + [trailing.strip()]

        m = METHOD_RE.fullmatch(buffer)
        if not m:
            raise ContractSyntaxError(f"interface {name}: cannot parse member {buffer!r}")

        returns, method_name, params = m.group(1), m.group(2), m.group(3)
        methods.append(Method(
            method_name,
            _parse_params(params, f"{name}::{method_name}", at),
            map_type(returns, f"{name}::{method_name} return", as_return=True),
            _collect_doc(pending)))
        pending = []
        buffer = ""

    if buffer:
        raise ContractSyntaxError(f"interface {name}: unterminated declaration {buffer!r}")
    return methods


def _parse_params(params: str, context: str, at: _Place) -> list[Param]:
    out: list[Param] = []
    if not params.strip():
        return out
    for part in _split_params(params):
        piece = part.strip()
        m = re.fullmatch(r"(.+?[>\w&])\s+(\w+)", piece)
        if not m:
            raise ContractSyntaxError(
                f"{context}: parameter {piece!r} has no name — an unnamed parameter cannot be "
                f"mirrored, and a guessed name would document nothing")
        name, cpp = m.group(2), m.group(1).strip()
        writable_reference = cpp.endswith("&") and not re.search(r"^const\b|\bconst\s*&$", cpp)
        if writable_reference or re.search(r"\bspan<(?!\s*const\b)", cpp):
            raise ContractSyntaxError(
                f"{context}: the method can write through parameter {name}, and arguments cross one "
                f"way: take it as const and return what is written")
        out.append(Param(name, map_type(cpp, f"{context} parameter {name}"), cpp, str(at)))
    return out


def _split_params(params: str) -> list[str]:
    """Split on commas that are not inside angle brackets."""
    parts, depth, current = [], 0, ""
    for ch in params:
        if ch == "<":
            depth += 1
        elif ch == ">":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append(current)
            current = ""
        else:
            current += ch
    if current.strip():
        parts.append(current)
    return parts


# ============================================================================== wire format
#
# Both sides of the boundary are emitted from this one parse, so they cannot disagree about field
# order or widths — the failure that would otherwise decode into plausible nonsense rather than
# failing. Little-endian throughout: every platform this runs on is.

@dataclass(frozen=True)
class BoundaryMethod:
    id: int
    interface: str          # TypeScript-facing name, e.g. ProjectManager
    cpp_interface: str      # e.g. IProjectManager
    method: str             # C++ name, e.g. Create
    wire_name: str          # e.g. ProjectManager.create
    params: list[Param]
    returns: str


def _index(module: Module) -> tuple[dict[str, Struct], dict[str, Enum], set[str]]:
    structs = {d.name: d for d in module.declarations if isinstance(d, Struct)}
    enums = {d.name: d for d in module.declarations if isinstance(d, Enum)}
    ids = {d.name for d in module.declarations if isinstance(d, IdAlias)}
    return structs, enums, ids


# Smallest number of bytes a value of each wire kind can occupy. Strings, byte runs and lists
# carry a 4-byte length prefix, so their minimum is that prefix with nothing after it.
_MIN_WIRE_BYTES = {"bool": 1, "f64": 8, "u64": 8, "string": 4, "bytes": 4}


def min_wire_size(kind: str, structs: dict[str, Struct], enums: set[str], ids: set[str],
                  seen: tuple[str, ...] = ()) -> int:
    """The fewest bytes a single encoded value of this kind can occupy.

    This is what bounds a decoded element count against the bytes actually present. Without it a
    count is only checked against one byte per element, and a payload can claim far more elements
    than it could possibly contain — the vector is sized from the claim, so a small malformed
    message turns into a very large allocation on a phone.
    """
    if kind in _MIN_WIRE_BYTES:
        return _MIN_WIRE_BYTES[kind]
    if kind.startswith("list:"):
        return 4                       # the count prefix; an empty list is the minimum
    name = kind[6:] if kind.startswith("named:") else kind
    if name in enums:
        return 4                       # encoded as its index
    if name in ids:
        return 8                       # encoded as a double
    if name in structs:
        # A struct that contained itself could not be encoded at all, but the generator should say
        # so rather than recursing until the stack runs out.
        if name in seen:
            raise ContractSyntaxError(f"{name} contains itself; that cannot be encoded")
        return sum(min_wire_size(wire_kind_from_ts(field.type), structs, enums, ids, seen + (name,))
                   for field in structs[name].fields)
    # A type the mirror does not know: assume nothing, and bound it by the smallest field there is.
    return 1


def method_table(module: Module) -> list[BoundaryMethod]:
    """Every method of every @facade interface, in declaration order, with dense ids."""
    methods: list[BoundaryMethod] = []
    for decl in module.declarations:
        if not isinstance(decl, Interface) or not decl.facade:
            continue
        facing = decl.name[1:] if decl.name.startswith("I") else decl.name
        for method in decl.methods:
            methods.append(BoundaryMethod(
                id=len(methods), interface=facing, cpp_interface=decl.name,
                method=method.name, wire_name=f"{facing}.{lower_camel(method.name)}",
                params=list(method.params), returns=method.returns))
    return methods


# --------------------------------------------------------------------------------- emitting

PREAMBLE = """/**
 * GENERATED FILE — DO NOT EDIT.
 *
 * Produced from the C++ contract headers by tools/contract_gen.py, which is the mechanism that
 * keeps this mirror from drifting (ADR 0009). To change anything here, change the header and
 * regenerate:
 *
 *     uv run tools/contract_gen.py
 *
 * Only interfaces marked `// @boundary` in C++ appear here: engines and the utilities bar never
 * cross into JavaScript.
 *
 * Identifiers are branded numbers rather than bigints; they are minted by the core and stay well
 * below 2^53. Content hashes are bigint, because the bits a double drops are the ones that decide
 * whether a build stage is reused; so is a capture's counter in `CaptureRevision`, kept exact so
 * that comparing it for equality needs no argument about its range.
 */

export type Result<T> = { ok: true; value: T } | { ok: false; status: Status };
"""


def lower_camel(name: str) -> str:
    return name[0].lower() + name[1:] if name else name


def _doc_block(doc: list[str], indent: str = "") -> list[str]:
    if not doc:
        return []
    if len(doc) == 1:
        return [f"{indent}/** {doc[0]} */"]
    out = [f"{indent}/**"]
    out += [f"{indent} * {line}".rstrip() for line in doc]
    out.append(f"{indent} */")
    return out


def emit_typescript(module: Module) -> str:
    out: list[str] = [PREAMBLE]

    for decl in module.declarations:
        if isinstance(decl, IdAlias):
            out += _doc_block(decl.doc)
            out.append(f"export type {decl.name} = number & "
                       f"{{ readonly __brand: '{decl.name}' }};")
            out.append("")
        elif isinstance(decl, Enum):
            out += _doc_block(decl.doc)
            union = " | ".join(f"'{m}'" for m in decl.members)
            out.append(f"export type {decl.name} = {union};")
            out.append("")
        elif isinstance(decl, Struct):
            out += _doc_block(decl.doc)
            out.append(f"export interface {decl.name} {{")
            for f in decl.fields:
                out += _doc_block(f.doc, "  ")
                out.append(f"  {f.name}: {f.type};")
            out.append("}")
            out.append("")
        elif isinstance(decl, Interface):
            name = decl.name[1:] if decl.name.startswith("I") else decl.name
            out += _doc_block(decl.doc)
            out.append(f"export interface {name} {{")
            for method in decl.methods:
                out += _doc_block(method.doc, "  ")
                args = ", ".join(f"{p.name}: {p.ts}" for p in method.params)
                out.append(f"  {lower_camel(method.name)}({args}): Promise<{method.returns}>;")
            out.append("}")
            out.append("")

    text = "\n".join(out).rstrip() + "\n"
    return re.sub(r"\n{3,}", "\n\n", text)


# ------------------------------------------------------------------------------------ driver

def _parse_contracts(root: Path) -> Module:
    base = root / "contracts/cpp/sphanorama"
    module = Module()
    umbrella = base / TYPES_UMBRELLA
    types = TYPES_INCLUDE_RE.findall(umbrella.read_text()) if umbrella.is_file() else []
    for rel in (*types, *INTERFACES_IN_ORDER):
        path = base / rel
        if not path.is_file():
            continue
        module.declarations.extend(
            parse(path.read_text(), str(path.relative_to(root))).declarations)
    module.host_calls = "\n".join(host_calls(path.read_text())
                                  for path in sorted((root / "bridge").rglob("*.cpp")))
    return module


def host_calls(source: str) -> str:
    """The `EM_JS` functions in a source file, without the comments that have a line of their own."""
    calls = "\n".join(HOST_CALL_RE.findall(source))
    return re.sub(r"^\s*//.*\n", "", calls, flags=re.M)


def generate(root: Path) -> str:
    return emit_typescript(_parse_contracts(root))


# Every generated artefact, keyed by its path relative to the repository root. CI regenerates all
# of them and fails on any diff, so a header change that is not regenerated is a red build rather
# than a boundary that disagrees with itself.
def generate_all(root: Path) -> dict[str, str]:
    module = _parse_contracts(root)
    return {
        "contracts/ts/contracts.d.ts": emit_typescript(module),
        "contracts/cpp/sphanorama/codec.h": emit_cpp_codec(module),
        "shell/src/bridge/codec.generated.ts": emit_ts_codec(module),
        "bridge/facade.generated.cpp": emit_cpp_facade(module),
        "shell/src/bridge/facade.generated.ts": emit_ts_facade(module),
    }


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--check", action="store_true",
                    help="fail if the committed mirror differs from what would be generated")
    ap.add_argument("--root", default=str(Path(__file__).resolve().parent.parent))
    args = ap.parse_args(argv[1:])

    root = Path(args.root)
    try:
        generated = generate_all(root)
    except ContractSyntaxError as exc:
        print(f"contract generation failed: {exc}", file=sys.stderr)
        return 2

    stale = []
    for relative, content in generated.items():
        target = root / relative
        if args.check:
            current = target.read_text() if target.is_file() else ""
            if current != content:
                stale.append(relative)
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(content)
        print(f"wrote {target}")

    if stale:
        for relative in stale:
            print(f"{relative} is stale", file=sys.stderr)
        print("run: uv run tools/contract_gen.py", file=sys.stderr)
        return 1
    return 0



# ========================================================================= codec and facade

CPP_CODEC_PREAMBLE = """// GENERATED FILE — DO NOT EDIT. Produced by tools/contract_gen.py.
//
// Per-type encoders over the hand-written primitives in sphanorama/wire.h. Both this and the
// TypeScript codec come from one parse of the contract headers, so the two sides cannot disagree
// about field order or widths — the failure that would decode into plausible nonsense rather
// than failing (ADR 0013).
//
// Only types reachable from a @boundary method are emitted: nothing else crosses.
#pragma once

#include "sphanorama/types.h"
#include "sphanorama/wire.h"

namespace sphanorama::codec {

using wire::Reader;
using wire::Writer;
"""

TS_CODEC_PREAMBLE = """/**
 * GENERATED FILE — DO NOT EDIT. Produced by tools/contract_gen.py.
 *
 * The TypeScript half of the boundary codec. Emitted from the same parse as the C++ half, so
 * field order and widths cannot drift apart (ADR 0013).
 */
import type * as C from '../../../contracts/ts/contracts';
import { Reader, Writer } from './wire';
"""


def _refuse_float(what: str, declared: Field | Param) -> None:
    # Everything with a fraction crosses as a double, so a float would be decoded by a narrowing
    # that is undefined for 1e300 and in practice an infinity, which passes a check for `> 0`.
    if _canonical_cpp(declared.cpp) == "float":
        raise ContractSyntaxError(
            f"{declared.place}: {what} {declared.name} is a float, which cannot be read back "
            f"from the double it crosses as; declare it double")


def _reachable_types(module: Module, methods: list[BoundaryMethod]) -> list[str]:
    """Names of every value type a boundary call can carry, in declaration order."""
    structs, enums, ids = _index(module)
    wanted: set[str] = set()

    def visit(kind: str) -> None:
        if kind.startswith("list:"):
            return visit(f"named:{kind[5:]}")
        if not kind.startswith("named:"):
            return
        name = kind[6:]
        if name in wanted:
            return
        if name in enums or name in ids:
            wanted.add(name)
            return
        struct = structs.get(name)
        if struct is None:
            raise ContractSyntaxError(f"boundary references unknown type {name!r}")
        wanted.add(name)
        for field in struct.fields:
            _refuse_float(f"{name} field", field)
            visit(_field_wire_kind(struct, field))

    for method in methods:
        visit(wire_kind_from_ts(method.returns))
        for param in method.params:
            _refuse_float(f"{method.wire_name} parameter", param)
            visit(wire_kind_from_ts(param.ts))

    order = [d.name for d in module.declarations
             if isinstance(d, (Struct, Enum, IdAlias)) and d.name in wanted]
    return order


def _field_wire_kind(struct: Struct, field: Field) -> str:
    return wire_kind_from_ts(field.type)


def wire_kind_from_ts(ts: str) -> str:
    """What a type crosses as, from the TypeScript type the parser mapped it to."""
    ts = ts.strip()
    m = re.fullmatch(r"Result<(.+)>", ts)
    if m:
        return wire_kind_from_ts(m.group(1))
    if ts == "void":
        return "void"
    if ts.endswith("[]"):
        inner = ts[:-2]
        return f"list:{inner}"
    if ts == "Uint8Array":
        return "bytes"
    if ts == "number":
        return "f64"
    if ts == "bigint":
        return "u64"
    if ts == "boolean":
        return "bool"
    if ts == "string":
        return "string"
    return f"named:{ts}"


def _cpp_put(kind: str, expr: str, enums: set[str], ids: set[str], qualifier: str = "") -> str:
    if kind == "bool":
        return f"out.PutBool({expr});"
    if kind == "f64":
        return f"out.PutF64(static_cast<double>({expr}));"
    if kind == "u64":
        return f"out.PutU64({expr});"
    if kind == "string":
        return f"out.PutString({expr});"
    if kind == "bytes":
        return f"out.PutBytes({expr});"
    if kind.startswith("list:"):
        inner = kind[5:]
        return (f"out.PutCount({expr}.size());\n"
                f"  for (const auto& item : {expr}) "
                f"{{ {_cpp_put(f'named:{inner}', 'item', enums, ids, qualifier)} }}")
    name = kind[6:]
    if name in enums:
        return f"out.PutI32(static_cast<int32_t>({expr}));"
    if name in ids:
        return f"out.PutF64(static_cast<double>({expr}.value));"
    return f"{qualifier}Encode(out, {expr});"


def _cpp_get(kind: str, target: str, enums: set[str], ids: set[str], qualifier: str = "",
             on_fail: str = "return false;", structs: dict[str, Struct] | None = None) -> str:
    if kind == "bool":
        return f"{target} = in.GetBool();"
    if kind == "f64":
        return f"{target} = static_cast<decltype({target})>(in.GetF64());"
    if kind == "u64":
        return f"{target} = in.GetU64();"
    if kind == "string":
        return f"{target} = in.GetString();"
    if kind == "bytes":
        return f"{target} = in.GetBytes();"
    if kind.startswith("list:"):
        inner = kind[5:]
        # GetCount fails the reader and returns 0 for a negative or oversized count, so resize is
        # safe without an early exit and the failure is still visible to the caller's check.
        guard = f"    if (!in.ok()) {on_fail}\n" if on_fail else ""
        # The element's real minimum size, not one byte. The count is what the vector is sized
        # from, so bounding it by a byte lets a small payload claim orders of magnitude more
        # elements than it could contain and turn into a very large allocation on a phone.
        smallest = min_wire_size(f"named:{inner}", structs or {}, enums, ids)
        return (f"{{ const size_t count = in.GetCount({smallest});\n"
                f"{guard}"
                f"    {target}.clear();\n"
                f"    {target}.resize(count);\n"
                f"    for (auto& item : {target}) "
                f"{{ {_cpp_get(f'named:{inner}', 'item', enums, ids, qualifier, on_fail, structs)} }} }}")
    name = kind[6:]
    if name in enums:
        return f"{target} = static_cast<{name}>(in.GetI32());"
    if name in ids:
        # Checked, not cast: the wire value is a double a client controls, and converting a NaN,
        # a negative or an out-of-range one to uint64_t is undefined behaviour.
        return f"{target}.value = in.GetId();"
    # With no early exit the reader carries the failure to the caller's single check. That is what
    # the facade needs: `break` there would leave the switch case before the block that encodes
    # the status, handing the client an empty buffer instead of InvalidArgument.
    if not on_fail:
        return f"(void){qualifier}Decode(in, {target});"
    return f"if (!{qualifier}Decode(in, {target})) {on_fail}"


def emit_cpp_codec(module: Module) -> str:
    structs, enum_map, id_set = _index(module)
    enums = set(enum_map)
    methods = method_table(module)
    names = _reachable_types(module, methods) if methods else [d.name for d in module.declarations
                                                              if isinstance(d, Struct)]
    emitted = [n for n in names if n in structs]

    out = [CPP_CODEC_PREAMBLE]
    for name in emitted:
        out.append(f"void Encode(Writer& out, const {name}& value);")
        out.append(f"bool Decode(Reader& in, {name}& value);")
    out.append("")

    for name in emitted:
        struct = structs[name]
        out.append(f"inline void Encode(Writer& out, const {name}& value) {{")
        if not struct.fields:
            out.append("  (void)out; (void)value;")
        for field in struct.fields:
            kind = _field_wire_kind(struct, field)
            out.append(f"  {_cpp_put(kind, f'value.{field.name}', enums, id_set)}")
        out.append("}")
        out.append("")
        out.append(f"inline bool Decode(Reader& in, {name}& value) {{")
        if not struct.fields:
            out.append("  (void)in; (void)value;")
        for field in struct.fields:
            kind = _field_wire_kind(struct, field)
            if _canonical_cpp(field.cpp) == "int64_t":
                # The same rule as the narrow integers below, through the one predicate that can
                # express a 64-bit bound. `GetInteger` refuses to instantiate for `int64_t` —
                # `IsRepresentableInteger` static_asserts `sizeof(T) <= 4`, because converting
                # `INT64_MAX` to a double rounds up and the range test would then accept a value
                # one past the end — so these fields were cast straight off `GetF64` instead.
                # Every timestamp in these contracts is one of them.
                out.append(f"  value.{field.name} = in.GetInt64();")
                continue
            if field.cpp in NARROW_INTEGERS:
                # Read as the integer the header declared rather than cast down from the double it
                # crossed as. `static_cast<int32_t>` of a NaN, an infinity or a 1e300 is undefined,
                # and every one of those is a value the far side can present — the same hazard
                # `GetId` exists for, and the same treatment.
                #
                # The wire is untouched: still a `PutF64` going out, so the golden hexes hold and
                # a decoder from before this change reads the same bytes. What changes is that a
                # number that was never an integer fails the reader instead of becoming one.
                out.append(f"  value.{field.name} = in.GetInteger<{field.cpp}>();")
                continue
            out.append(f"  {_cpp_get(kind, f'value.{field.name}', enums, id_set, structs=structs)}")
        out.append("  return in.ok();")
        out.append("}")
        out.append("")

    out.append("}  // namespace sphanorama::codec")
    return re.sub(r"\n{3,}", "\n\n", "\n".join(out)) + "\n"


def _ts_put(kind: str, expr: str, enums: dict[str, Enum], ids: set[str],
            writer: str = "out", qualifier: str = "") -> str:
    if kind == "bool":
        return f"{writer}.bool({expr});"
    if kind == "f64":
        return f"{writer}.f64({expr});"
    if kind == "u64":
        return f"{writer}.u64({expr});"
    if kind == "string":
        return f"{writer}.string({expr});"
    if kind == "bytes":
        return f"{writer}.bytes({expr});"
    if kind.startswith("list:"):
        inner = kind[5:]
        return (f"{writer}.count({expr}.length);\n"
                f"  for (const item of {expr}) "
                f"{{ {_ts_put(f'named:{inner}', 'item', enums, ids, writer, qualifier)} }}")
    name = kind[6:]
    if name in enums:
        return f"{writer}.i32({qualifier}{name}Values.indexOf({expr}));"
    if name in ids:
        return f"{writer}.f64({expr});"
    return f"{qualifier}encode{name}({writer}, {expr});"


def _ts_get(kind: str, enums: dict[str, Enum], ids: set[str],
            reader: str = "input", qualifier: str = "") -> str:
    if kind == "bool":
        return f"{reader}.bool()"
    if kind == "f64":
        return f"{reader}.f64()"
    if kind == "u64":
        return f"{reader}.u64()"
    if kind == "string":
        return f"{reader}.string()"
    if kind == "bytes":
        return f"{reader}.bytes()"
    if kind.startswith("list:"):
        inner = kind[5:]
        return (f"Array.from({{ length: {reader}.count() }}, () => "
                f"{_ts_get(f'named:{inner}', enums, ids, reader, qualifier)})")
    name = kind[6:]
    if name in enums:
        return f"{qualifier}{name}Values[{reader}.i32()]"
    if name in ids:
        return f"{reader}.f64() as C.{name}"
    return f"{qualifier}decode{name}({reader})"


def emit_ts_codec(module: Module) -> str:
    structs, enum_map, id_set = _index(module)
    methods = method_table(module)
    names = _reachable_types(module, methods) if methods else [d.name for d in module.declarations
                                                               if isinstance(d, Struct)]

    out = [TS_CODEC_PREAMBLE]
    for name in names:
        if name in enum_map:
            members = ", ".join(f"'{m}'" for m in enum_map[name].members)
            out.append(f"export const {name}Values: C.{name}[] = [{members}];")
    out.append("")

    for name in names:
        struct = structs.get(name)
        if struct is None:
            continue
        out.append(f"export function encode{name}(out: Writer, value: C.{name}): void {{")
        if not struct.fields:
            out.append("  void out; void value;")
        for field in struct.fields:
            kind = _field_wire_kind(struct, field)
            out.append(f"  {_ts_put(kind, f'value.{field.name}', enum_map, id_set)}")
        out.append("}")
        out.append("")
        out.append(f"export function decode{name}(input: Reader): C.{name} {{")
        out.append("  return {")
        for field in struct.fields:
            kind = _field_wire_kind(struct, field)
            out.append(f"    {field.name}: {_ts_get(kind, enum_map, id_set)},")
        out.append("  };")
        out.append("}")
        out.append("")

    return re.sub(r"\n{3,}", "\n\n", "\n".join(out)).rstrip() + "\n"

# ------------------------------------------------------------------------- facade dispatch

CPP_FACADE_PREAMBLE = """// GENERATED FILE — DO NOT EDIT. Produced by tools/contract_gen.py.
//
// Dispatch for every @boundary method: decode the arguments, call the manager the runtime holds,
// encode the Result. Generated because a hand-written switch over a growing method list is a
// place to forget a case, and a forgotten case is a call that exists on one side only.
//
// Method ids are dense and published by name (sph_facade_method_name), so the client resolves
// names rather than hard-coding ids that shift the day a method is inserted above them.
#include "facade.h"

#include <span>
#include <string>
#include <utility>
#include <vector>

#include "sphanorama/codec.h"
#include "runtime.h"

namespace {

using sphanorama::wire::Reader;
using sphanorama::wire::Writer;

// The single result buffer the C ABI hands back. One call is in flight at a time by
// construction: the core runs on its own worker and the facade is synchronous.
std::vector<uint8_t> g_result;

void PutStatus(Writer& out, const sphanorama::Status& status) {
  out.PutI32(static_cast<int32_t>(status.code));
  out.PutString(status.component);
  out.PutString(status.detail);
}
"""

TS_FACADE_PREAMBLE = """/**
 * GENERATED FILE — DO NOT EDIT. Produced by tools/contract_gen.py.
 *
 * Typed proxies over the facade. Each method encodes its arguments with the generated codec,
 * calls across the boundary by *name*, and decodes a Result — so a client never sees a method id
 * and cannot be broken by one shifting.
 */
import type * as C from '../../../contracts/ts/contracts';
import { Reader, Writer } from './wire';
import type { FacadeCall } from './facade';
import { decodeStatus, malformedResponse } from './facade';
import * as codec from './codec.generated';
"""


def _cpp_result_encode(kind: str, enums: set[str], ids: set[str]) -> str:
    if kind == "void":
        return ""
    return _cpp_put(kind, "result.value", enums, ids, qualifier="codec::")


# From the macro to the first `});` that begins a line, which is how each one here is laid out.
HOST_CALL_RE = re.compile(r"^EM_JS\(.*?^\}\);", re.M | re.S)


def contract_fingerprint(module: Module) -> int:
    """A number for what crosses and how, which a page and a core compare before either reads the
    other. Taken from the wire, the signatures and the functions the core calls in the page, so a
    comment does not change it."""
    # With the arguments' names, since two of one type can change places.
    calls = [f"{m.wire_name}({', '.join(f'{p.name}: {p.ts}' for p in m.params)}): {m.returns}"
             for m in method_table(module)]
    crossing = "\n".join([emit_cpp_codec(module), emit_ts_codec(module), *calls,
                          module.host_calls])
    # 31 bits, so that it is the same number as an int32_t and in JavaScript.
    return int(hashlib.sha256(crossing.encode()).hexdigest()[:8], 16) & 0x7FFFFFFF


def emit_cpp_facade(module: Module) -> str:
    structs, enum_map, id_set = _index(module)
    enums = set(enum_map)
    methods = method_table(module)

    out = [CPP_FACADE_PREAMBLE]
    out.append("const char* const kMethodNames[] = {")
    for method in methods:
        out.append(f'    "{method.wire_name}",')
    out.append("};")
    out.append("")
    out.append("constexpr int32_t kMethodCount = "
               f"{len(methods)};")
    out.append("")
    out.append("}  // namespace")
    out.append("")
    out.append("extern \"C\" {")
    out.append("")
    out.append("SPH_EXPORT int32_t sph_contract_fingerprint() { return "
               f"{contract_fingerprint(module)}; }}")
    out.append("")
    out.append("SPH_EXPORT int32_t sph_facade_method_count() { return kMethodCount; }")
    out.append("")
    out.append("SPH_EXPORT const char* sph_facade_method_name(int32_t id) {")
    out.append("  if (id < 0 || id >= kMethodCount) return nullptr;")
    out.append("  return kMethodNames[id];")
    out.append("}")
    out.append("")
    out.append("SPH_EXPORT const uint8_t* sph_facade_result() { return g_result.data(); }")
    out.append("")
    out.append("SPH_EXPORT int32_t sph_facade_call(int32_t methodId, const uint8_t* args,")
    out.append("                                   int32_t argsLen) {")
    out.append("  using namespace sphanorama;")
    out.append("  Reader in(args, argsLen < 0 ? 0u : static_cast<size_t>(argsLen));")
    out.append("  Writer out;")
    out.append("  auto& runtime = bridge::Runtime::Instance();")
    out.append("  (void)runtime;")
    out.append("")
    out.append("  switch (methodId) {")

    for method in methods:
        accessor = _runtime_accessor(method.interface)
        out.append(f"    case {method.id}: {{  // {method.wire_name}")
        arg_names = []
        for param in method.params:
            kind = wire_kind_from_ts(param.ts)
            decl, expr = _cpp_param_decl(param, kind, enums, id_set, structs)
            out.extend("      " + line for line in decl)
            arg_names.append(expr)
        if method.params:
            out.append("      if (!in.ok()) {")
            out.append("        PutStatus(out, Fail(StatusCode::InvalidArgument, \"facade\",")
            out.append("                            \"malformed arguments\"));")
            out.append("        break;")
            out.append("      }")
        call = f"runtime.{accessor}().{method.method}({', '.join(arg_names)})"
        ret_kind = wire_kind_from_ts(method.returns)
        if ret_kind == "void":
            out.append(f"      const Status status = {call};")
            out.append("      PutStatus(out, status);")
        else:
            out.append(f"      auto result = {call};")
            out.append("      PutStatus(out, result.status);")
            out.append("      if (result.ok()) {")
            out.append(f"        {_cpp_result_encode(ret_kind, enums, id_set)}")
            out.append("      }")
        out.append("      break;")
        out.append("    }")

    out.append("    default:")
    out.append("      // A client bundle can be older than the core it loaded; an unknown id is a")
    out.append("      // version mismatch to report, not a crash.")
    out.append("      PutStatus(out, Fail(StatusCode::NotFound, \"facade\", \"unknown method id\"));")
    out.append("      break;")
    out.append("  }")
    out.append("")
    out.append("  g_result = std::move(out).Take();")
    out.append("  return static_cast<int32_t>(g_result.size());")
    out.append("}")
    out.append("")
    out.append("}  // extern \"C\"")
    return re.sub(r"\n{3,}", "\n\n", "\n".join(out)) + "\n"


def _runtime_accessor(interface: str) -> str:
    return lower_camel(interface).replace("Manager", "")


def _cpp_param_decl(param: Param, kind: str, enums: set[str], ids: set[str],
                    structs: dict[str, Struct]) -> tuple[list[str], str]:
    """Lines declaring a decoded parameter, and the expression to pass to the manager."""
    name = param.name
    if kind.startswith("list:"):
        inner = kind[5:]
        decode = _cpp_get(kind, name, enums, ids, qualifier="codec::", on_fail="", structs=structs)
        return ([f"std::vector<{inner}> {name};", decode], f"std::span<const {inner}>({name})")

    decode = _cpp_get(kind, name, enums, ids, qualifier="codec::", on_fail="", structs=structs)
    # The declared C++ type where the header names an arithmetic one, so that an `int32_t`
    # parameter arrives as an `int32_t` rather than as the `double` the mirror maps every number
    # onto — a narrowing the core refuses to compile. Strings are excluded deliberately: a
    # `std::string_view` parameter has to be decoded into something that owns its bytes.
    #
    # Canonicalised first, because the parser keeps a parameter's type as written: `const int32_t`
    # and `int32_t&` are the same type to a caller and neither matches the table, so a header that
    # spelled either would silently fall back to `double` and reinstate the narrowing this exists
    # to remove.
    declared = _canonical_cpp(param.cpp)
    declared = declared if declared in ARITHMETIC_SCALARS else None
    if declared == "int64_t":
        # Through the 64-bit predicate, for the same reason and by the same rule as the fields
        # below. `GetInteger` cannot take an `int64_t` — `IsRepresentableInteger` static_asserts
        # `sizeof(T) <= 4`, because converting `INT64_MAX` to a double rounds up and its range test
        # would then admit a value one past the end — so a parameter of this width fell through to
        # a raw cast while every narrower one was checked. The fields got `GetInt64` a round
        # earlier than the parameters, which is backwards: a parameter is the door a facade client
        # knocks on directly.
        decode = f"{name} = in.GetInt64();"
    elif declared in NARROW_INTEGERS:
        # Read as the integer it is rather than cast from the double it crossed as. Every number
        # crosses as a double — JavaScript has no other kind — and `static_cast` of a NaN, an
        # infinity or an out-of-range value is undefined. `GetInteger` refuses those the way
        # `GetId` refuses an unrepresentable identifier, so the facade answers "malformed
        # arguments" instead of passing on whatever the cast produced.
        #
        # The wire format is untouched: it is still an f64 on the wire, because a struct *field*
        # of the same C++ type still crosses that way and one type crossing two ways depending on
        # whether it is a field or a parameter would be worse than the lossy-but-uniform rule.
        # Moving both is a change of its own (ADR 0038's consequences).
        decode = f"{name} = in.GetInteger<{declared}>();"
    return ([f"{declared or _cpp_type_for(param.ts, enums, ids)} {name}{{}};", decode], name)


def _cpp_type_for(ts: str, enums: set[str], ids: set[str]) -> str:
    if ts == "number":
        return "double"
    if ts == "bigint":
        return "uint64_t"
    if ts == "boolean":
        return "bool"
    if ts == "string":
        return "std::string"
    if ts == "Uint8Array":
        return "std::vector<uint8_t>"
    return ts


def _ts_param_type(ts: str) -> str:
    """Primitives are themselves; anything named comes from the generated contracts module."""
    if ts in ("number", "boolean", "string", "bigint", "Uint8Array", "void"):
        return ts
    if ts.endswith("[]"):
        return f"C.{ts[:-2]}[]"
    return f"C.{ts}"


def emit_ts_facade(module: Module) -> str:
    _structs, enum_map, id_set = _index(module)
    methods = method_table(module)

    by_interface: dict[str, list[BoundaryMethod]] = {}
    for method in methods:
        by_interface.setdefault(method.interface, []).append(method)

    out = [TS_FACADE_PREAMBLE]
    out.append("/** What this side was generated from, compared with the core's own at boot. */")
    out.append(f"export const CONTRACT_FINGERPRINT = {contract_fingerprint(module)};")
    out.append("")
    for interface, group in by_interface.items():
        out.append(f"export function create{interface}Proxy(call: FacadeCall) {{")
        out.append("  return {")
        for method in group:
            params = ", ".join(f"{p.name}: {_ts_param_type(p.ts)}" for p in method.params)
            out.append(f"    async {lower_camel(method.method)}({params}) {{")
            out.append("      const args = new Writer();")
            for param in method.params:
                kind = wire_kind_from_ts(param.ts)
                out.append(
                    f"      {_ts_put(kind, param.name, enum_map, id_set, 'args', 'codec.')}")
            out.append(f"      const raw = await call('{method.wire_name}', args.finish());")
            out.append("      const input = new Reader(raw);")
            out.append("      const status = decodeStatus(input);")
            ret_kind = wire_kind_from_ts(method.returns)
            if ret_kind == "void":
                out.append("      return status.code === 'Ok'")
                out.append("        ? ({ ok: true, value: undefined } as const)")
                out.append("        : ({ ok: false, status } as const);")
            else:
                out.append("      if (status.code !== 'Ok') return { ok: false, status } as const;")
                # Decoded into a temporary and checked before it is handed over: a failed Reader
                # returns zeros forever rather than throwing, so a response carrying nothing but
                # a valid Ok status would otherwise become a successful empty result.
                out.append("      const value = "
                           f"{_ts_get(ret_kind, enum_map, id_set, 'input', 'codec.')};")
                out.append("      if (!input.ok) return { ok: false, status: malformedResponse(")
                out.append(f"        'malformed response: {method.wire_name} returned a "
                           "value that did not decode') } as const;")
                out.append("      return { ok: true, value } as const;")
            out.append("    },")
        out.append("  };")
        out.append("}")
        out.append("")

    return re.sub(r"\n{3,}", "\n\n", "\n".join(out)).rstrip() + "\n"


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
