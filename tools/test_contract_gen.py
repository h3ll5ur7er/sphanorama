"""Tests for the C++ -> TypeScript contract generator.

The generator's job is to make drift impossible, so its most important property is not what it
emits but what it *refuses*: anything outside the declared subset must be a hard error, or the
header quietly grows constructs the mirror silently drops.
"""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import contract_gen  # noqa: E402

PRELUDE = "namespace sphanorama {\n"
POSTLUDE = "}  // namespace sphanorama\n"


def parse(body: str):
    return contract_gen.parse(PRELUDE + body + POSTLUDE)


def emit(body: str) -> str:
    return contract_gen.emit_typescript(parse(body))


class IdTest(unittest.TestCase):
    def test_id_aliases_become_branded_numbers(self):
        ts = emit("using NodeId = Id<NodeTag>;\n")
        self.assertIn("export type NodeId = number & { readonly __brand: 'NodeId' };", ts)


class EnumTest(unittest.TestCase):
    def test_enum_becomes_a_string_literal_union(self):
        ts = emit("enum class Residency : uint8_t { HeapPinned, Spilled };\n")
        self.assertIn("export type Residency = 'HeapPinned' | 'Spilled';", ts)

    def test_enum_with_explicit_values_keeps_its_member_names(self):
        ts = emit("enum class StatusCode : uint16_t { Ok = 0, NotFound, Internal };\n")
        self.assertIn("'Ok' | 'NotFound' | 'Internal'", ts)

    def test_an_explicit_value_that_is_not_the_members_index_is_refused(self):
        # C++ sends the value and TypeScript reads an index into the member list, so any other value
        # arrives as a neighbour's name.
        for members in ("Low = 1, High = 5", "Low, High = 5", "Low = 0, High = 0",
                        "Low, High = kLast"):
            with self.subTest(members=members), \
                    self.assertRaises(contract_gen.ContractSyntaxError) as refused:
                parse(f"enum class Level : uint8_t {{ {members} }};\n")
            self.assertIn("Level", str(refused.exception))
        emit("enum class Level : uint8_t { Low = 0, High = 1 };\n")

    def test_a_trailing_comment_on_an_enum_member_keeps_the_next_member(self):
        # Joined into one line before comments were cut, a trailing comment swallowed the member
        # after it, and every ordinal past it decoded one place off in the page.
        ts = emit("enum class E : uint8_t {\n  A,  // the first\n  B,\n  C  // the last\n};\n")
        self.assertIn("'A' | 'B' | 'C'", ts)

    def test_multiline_enum_bodies_parse(self):
        ts = emit("enum class BuildStage : uint8_t {\n  Queued, Features,\n  Complete\n};\n")
        self.assertIn("'Queued' | 'Features' | 'Complete'", ts)


class StructTest(unittest.TestCase):
    def test_struct_becomes_an_interface_with_mapped_field_types(self):
        ts = emit("struct Vec3 { double x = 0; double y = 0; };\n")
        self.assertIn("export interface Vec3 {", ts)
        self.assertIn("x: number;", ts)

    def test_comma_separated_fields_expand(self):
        ts = emit("struct Vec3 { double x = 0, y = 0, z = 0; };\n")
        for axis in "xyz":
            self.assertIn(f"{axis}: number;", ts)

    def test_a_braced_initialiser_is_one_field_not_four(self):
        # A default that is not the type's own default is spelled with braces, and the commas
        # inside them are not declarator separators: splitting there reads `0 }` as a field name.
        # And a declarator after one: a depth that never comes back down swallows the rest.
        # And a nested one, where a depth reset to zero rather than decremented splits inside it.
        fields = parse("struct S { Quat rotation{0, 0, 0, 0}, spare; double x{1}, y = 0;"
                       " FramePrior p{{3}, Quat{1, 0, 0, 0}}, after; };\n")
        [s] = [d for d in fields.declarations if getattr(d, "name", None) == "S"]
        self.assertEqual([f.name for f in s.fields], ["rotation", "spare", "x", "y", "p", "after"])
        self.assertEqual(s.fields[0].type, "Quat")

    def test_a_brace_in_a_comment_does_not_end_the_struct(self):
        # Prose may name a brace. Counted as code, one ended the struct early and every field after
        # it - and the next declaration - went missing from the mirror and both codecs silently.
        module = parse("struct S {\n"
                       "  // a `}` alone, so the comment braces do not balance\n"
                       "  // a `{` and a `}` in the doc of the first field\n"
                       "  // and one `{` alone\n"
                       "  double a = 0;  // and `}` trailing it\n"
                       "  double b = 0;\n"
                       "};  // `}`\n"
                       "struct T { double c = 0; };\n")
        structs = {d.name: [f.name for f in d.fields]
                   for d in module.declarations if hasattr(d, "fields")}
        self.assertEqual(structs, {"S": ["a", "b"], "T": ["c"]})

    def test_scalar_kinds_map_to_typescript(self):
        ts = emit("struct S {\n"
                  "  int32_t count = 0;\n"
                  "  bool enabled = false;\n"
                  "  double ratio = 0;\n"
                  "  std::string title;\n"
                  "  uint64_t contentHash = 0;\n"
                  "};\n")
        self.assertIn("count: number;", ts)
        self.assertIn("enabled: boolean;", ts)
        self.assertIn("ratio: number;", ts)
        self.assertIn("title: string;", ts)
        # A 64-bit hash does not survive a JS number; emitting one would corrupt build
        # fingerprints in a way nothing would notice until a rebuild silently reused a stale tile.
        self.assertIn("contentHash: bigint;", ts)

    def test_vectors_become_arrays(self):
        ts = emit("struct GhostReport { std::vector<GhostRegion> regions; };\n")
        self.assertIn("regions: GhostRegion[];", ts)

    def test_byte_spans_become_uint8array(self):
        # Encoded image bytes as number[] would marshal one JS number per byte — megabytes of
        # boxed values per export, for a payload that is already a byte buffer on both sides.
        ts = emit("struct S { std::vector<uint8_t> bytes; };\n")
        self.assertIn("bytes: Uint8Array;", ts)

    def test_named_types_pass_through(self):
        ts = emit("struct Candidate { NodeId node; QualityScore quality; };\n")
        self.assertIn("node: NodeId;", ts)
        self.assertIn("quality: QualityScore;", ts)

    def test_doc_comments_are_carried_across(self):
        ts = emit("// A handle, not a buffer.\nstruct FrameRef { FrameId id; };\n")
        self.assertIn("A handle, not a buffer.", ts)


class InterfaceTest(unittest.TestCase):
    """Only interfaces marked @boundary are mirrored: engines never cross into JavaScript."""

    def test_unmarked_interface_is_not_emitted(self):
        ts = emit("class IPoseEngine {\n public:\n"
                  "  virtual Status Reset(PoseMode mode) = 0;\n};\n")
        self.assertNotIn("PoseEngine", ts)

    def test_marked_interface_is_emitted_without_the_leading_i(self):
        ts = emit("// @boundary\nclass IProjectManager {\n public:\n"
                  "  virtual Status Delete(ProjectId project) = 0;\n};\n")
        self.assertIn("export interface ProjectManager {", ts)

    def test_a_trailing_comment_on_a_method_keeps_the_next_method(self):
        # A declaration is read until its `;`. With the comment left on, the `;` hid inside it,
        # the next method joined the same buffer, and the match took the first and dropped it.
        ts = emit("// @boundary\nclass IProjectManager {\n public:\n"
                  "  virtual Status Delete(ProjectId project) = 0;  // [the caller's]\n"
                  "  virtual Status Archive(ProjectId project) = 0;\n};\n")
        self.assertIn("delete(project: ProjectId)", ts)
        self.assertIn("archive(project: ProjectId)", ts)
        # And the comment is the method's doc, as a field's trailing comment is the field's —
        # this method's, not the next one's.
        self.assertIn("/** [the caller's] */\n  delete(project: ProjectId)", ts)
        self.assertNotIn("[the caller's] */\n  archive(", ts)

    def test_a_comment_inside_a_declaration_is_refused_not_misfiled(self):
        # On a parameter's line it became an unattributed line of the method's doc, and on a line
        # of its own it vanished. Only the member carries doc across (ADR 0009).
        for inside in ("  virtual Status Delete(ProjectId project,  // [the caller's]\n"
                       "                         bool purge) = 0;\n",
                       "  virtual Status Delete(ProjectId project,\n"
                       "                        // [the caller's]\n"
                       "                        bool purge) = 0;\n"):
            with self.subTest(inside=inside), self.assertRaises(contract_gen.ContractSyntaxError):
                parse("// @boundary\nclass IProjectManager {\n public:\n" + inside + "};\n")
        # The line that ends one is the declaration's own, as a one-line declaration's is.
        ts = emit("// @boundary\nclass IProjectManager {\n public:\n"
                  "  virtual Status Delete(ProjectId project,\n"
                  "                        bool purge) = 0;  // [the caller's]\n};\n")
        self.assertIn("delete(project: ProjectId, purge: boolean)", ts)
        self.assertIn("[the caller's]", ts)

    def test_two_declarations_on_one_line_are_refused_not_halved(self):
        # Matched from the start only, the first declaration was taken and the second dropped.
        with self.assertRaises(contract_gen.ContractSyntaxError):
            parse("// @boundary\nclass IProjectManager {\n public:\n"
                  "  virtual Status Delete(ProjectId project) = 0;"
                  " virtual Status Archive(ProjectId project) = 0;\n};\n")

    def test_methods_become_lower_camel_case_and_async(self):
        ts = emit("// @boundary\nclass IProjectManager {\n public:\n"
                  "  virtual Result<ProjectId> Create(std::string_view title) = 0;\n};\n")
        self.assertIn("create(title: string): Promise<Result<ProjectId>>;", ts)

    def test_status_returning_methods_become_result_void(self):
        # Status and Result<T> are the same thing on the wire; collapsing Status to a bare void
        # would lose the failure channel entirely.
        ts = emit("// @boundary\nclass IProjectManager {\n public:\n"
                  "  virtual Status Delete(ProjectId project) = 0;\n};\n")
        self.assertIn("delete(project: ProjectId): Promise<Result<void>>;", ts)

    def test_span_and_vector_parameters_become_arrays(self):
        ts = emit("// @boundary\nclass ICaptureSessionManager {\n public:\n"
                  "  virtual Status OnMotion(std::span<const ImuSample> samples) = 0;\n};\n")
        self.assertIn("onMotion(samples: ImuSample[]): Promise<Result<void>>;", ts)

    def test_const_reference_parameters_lose_their_decoration(self):
        ts = emit("// @boundary\nclass ICaptureSessionManager {\n public:\n"
                  "  virtual Status Begin(const CapturePlanSpec& spec) = 0;\n};\n")
        self.assertIn("begin(spec: CapturePlanSpec): Promise<Result<void>>;", ts)

    def test_a_parameter_the_method_could_write_through_is_refused(self):
        # It would be mirrored as an input, and what the manager wrote would never cross back.
        def interface(parameter):
            return ("// @boundary\nclass ICaptureSessionManager {\n public:\n"
                    f"  virtual Status Begin({parameter}) = 0;\n}};\n")
        for parameter in ("CapturePlanSpec& spec", "std::vector<NodeId>& cells",
                          "std::span<const Sample>& samples", "CapturePlanSpec&& spec",
                          "std::span<uint8_t> into"):
            with self.subTest(parameter=parameter), \
                    self.assertRaises(contract_gen.ContractSyntaxError) as refused:
                parse(interface(parameter))
            self.assertIn("Begin", str(refused.exception))
        for parameter in ("const CapturePlanSpec& spec", "CapturePlanSpec const& spec"):
            self.assertIn("begin(spec: CapturePlanSpec)", emit(interface(parameter)))

    def test_a_marker_the_generator_cannot_follow_is_refused(self):
        # Read as no interface at all, each would leave the mirror and the dispatch without it and
        # say nothing.
        body = " {\n public:\n  virtual Status Delete(ProjectId project) = 0;\n};\n"
        for declaration in ("// @boundary @facade\nclass IProjectManager final" + body,
                            "// @boundary\nclass IProjectManager : public IBase" + body,
                            "// @boundary\nclass IProjectManager\n" + body,
                            "// @boundary\n\nclass IProjectManager" + body,
                            "// @boundary\nstruct IProjectManager" + body,
                            "// @facade\nclass IProjectManager" + body):
            with self.subTest(declaration=declaration), \
                    self.assertRaises(contract_gen.ContractSyntaxError):
                parse(declaration)

    def test_every_comment_style_can_carry_a_marker(self):
        for slashes in ("//", "///", "//!"):
            with self.subTest(slashes=slashes):
                self.assertIn("ProjectManager", emit(
                    f"{slashes} @boundary @facade\nclass IProjectManager {{\n public:\n"
                    "  virtual Status Delete(ProjectId project) = 0;\n};\n"))

    def test_a_type_it_cannot_read_is_refused_and_not_left_out(self):
        for head in ("struct [[nodiscard]] Thing", "struct Thing final", "struct Thing\n",
                     "enum Colour", "class [[nodiscard]] IThing"):
            with self.subTest(head=head), self.assertRaises(contract_gen.ContractSyntaxError):
                parse(f"{head} {{\n  int32_t count = 0;\n}};\n")
        # A forward declaration has nothing to leave out.
        self.assertEqual(parse("struct [[nodiscard]] Thing;\nclass IThing;\n").declarations, [])

    def test_a_marker_inside_a_sentence_is_refused_not_guessed_at(self):
        # Either reading would be silent: the interface crosses unasked, or does not cross.
        for comment in ("// V3, things. @boundary @facade", "// Not marked @boundary: it moves bytes.",
                        "/** @boundary @facade */", "/**\n * @boundary\n */"):
            with self.subTest(comment=comment), \
                    self.assertRaises(contract_gen.ContractSyntaxError) as refused:
                parse(comment + "\nclass IThing {\n public:\n"
                      "  virtual Status Drop(FrameId frame) = 0;\n};\n")
            self.assertIn("begins its comment line", str(refused.exception))
        with self.assertRaises(contract_gen.ContractSyntaxError):
            parse("class IThing {  // @boundary\n public:\n"
                  "  virtual Status Drop(FrameId frame) = 0;\n};\n")

    def test_trailing_const_on_a_method_is_accepted(self):
        ts = emit("// @boundary\nclass ICaptureSessionManager {\n public:\n"
                  "  virtual Result<CapturePlan> GetPlan() const = 0;\n};\n")
        self.assertIn("getPlan(): Promise<Result<CapturePlan>>;", ts)


class StrictnessTest(unittest.TestCase):
    """What the generator refuses is the whole point: silence here means silent drift."""

    def test_unknown_scalar_type_is_rejected(self):
        with self.assertRaises(contract_gen.ContractSyntaxError):
            parse("struct S { long double weird = 0; };\n")

    def test_unnamed_parameter_is_rejected(self):
        # An unnamed parameter cannot be mirrored, and guessing a name would produce a TS
        # signature that compiles but means nothing to a caller.
        with self.assertRaises(contract_gen.ContractSyntaxError):
            parse("// @boundary\nclass IX {\n public:\n"
                  "  virtual Status Go(const BurstSpec&) = 0;\n};\n")

    def test_pointer_field_is_rejected(self):
        with self.assertRaises(contract_gen.ContractSyntaxError):
            parse("struct S { int32_t* ptr = nullptr; };\n")

    def test_a_refusal_names_the_header_and_the_line(self):
        # Three bodies, each with its own reader, and the line is the member's rather than the
        # declaration's: an interface here can run to two hundred lines.
        for header, line in (
                ("enum class E {\n  A,\n  B = 7\n};\n", 3),
                ("// A doc line.\nstruct S {\n  double a = 0;\n\n  long double b = 0;\n};\n", 5),
                ("// @boundary\nclass IX {\n public:\n  virtual Status A() = 0;\n"
                 "  virtual Status B(Spec& out) = 0;\n};\n", 5),
                ("double a = 0;\n// @boundary\nclass IX final {\n};\n", 3)):
            with self.subTest(header=header), \
                    self.assertRaises(contract_gen.ContractSyntaxError) as refused:
                contract_gen.parse(header, "types/thing.h")
            self.assertTrue(str(refused.exception).startswith(f"types/thing.h:{line}: "),
                            str(refused.exception))

    def test_error_names_the_construct_it_could_not_parse(self):
        with self.assertRaises(contract_gen.ContractSyntaxError) as ctx:
            parse("struct S { long double weird = 0; };\n")
        self.assertIn("weird", str(ctx.exception))


class GeneratedFileTest(unittest.TestCase):
    def test_output_is_marked_as_generated(self):
        ts = emit("using NodeId = Id<NodeTag>;\n")
        self.assertIn("DO NOT EDIT", ts)

    def test_generation_is_deterministic(self):
        # CI diffs the regenerated file against the committed one, so any run-to-run instability
        # would show up as a permanently red build.
        body = "enum class Residency : uint8_t { HeapPinned, Spilled };\nstruct S { bool a = false; };\n"
        self.assertEqual(emit(body), emit(body))


class RealHeaderTest(unittest.TestCase):
    """The generator has to cope with the actual contract header, not just fixtures."""

    def setUp(self):
        self.contracts = Path(__file__).parent.parent / "contracts/cpp/sphanorama"

    def test_the_real_types_headers_parse(self):
        names = {d.name for header in (self.contracts / "types").glob("*.h")
                 for d in contract_gen.parse(header.read_text()).declarations}
        self.assertIn("FrameRef", names)
        self.assertIn("StatusCode", names)
        self.assertIn("NodeId", names)

    def test_types_h_gathers_every_header_beside_it(self):
        # The generator reads the types through these includes, so a header missing from them would
        # reach neither the mirror nor the codec.
        gathered = contract_gen.TYPES_INCLUDE_RE.findall((self.contracts / "types.h").read_text())
        present = [f"types/{p.name}" for p in (self.contracts / "types").glob("*.h")]
        self.assertCountEqual(gathered, present)

    def test_the_committed_mirror_is_up_to_date(self):
        # This is the drift check itself, run as a unit test so it fails locally before CI.
        root = Path(__file__).parent.parent
        expected = contract_gen.generate(root)
        actual = (root / "contracts/ts/contracts.d.ts").read_text()
        self.assertEqual(actual, expected,
                         "contracts/ts/contracts.d.ts is stale — run tools/contract_gen.py")


class CommandLineTest(unittest.TestCase):
    def script(self):
        return Path(__file__).parent / "contract_gen.py"

    def test_check_mode_exits_zero_when_the_mirror_matches(self):
        r = subprocess.run([sys.executable, str(self.script()), "--check"],
                           capture_output=True, text=True,
                           cwd=str(Path(__file__).parent.parent))
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_check_mode_exits_nonzero_on_a_stale_mirror(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "contracts/cpp/sphanorama/types").mkdir(parents=True)
            (root / "contracts/ts").mkdir(parents=True)
            (root / "contracts/cpp/sphanorama/types.h").write_text(
                '#include "sphanorama/types/ids.h"\n')
            (root / "contracts/cpp/sphanorama/types/ids.h").write_text(
                PRELUDE + "using NodeId = Id<NodeTag>;\n" + POSTLUDE)
            (root / "contracts/ts/contracts.d.ts").write_text("stale\n")
            r = subprocess.run([sys.executable, str(self.script()), "--check", "--root", str(root)],
                               capture_output=True, text=True)
            self.assertNotEqual(r.returncode, 0)
            self.assertIn("stale", (r.stdout + r.stderr).lower())


if __name__ == "__main__":
    unittest.main()
