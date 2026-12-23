"""Tests for the layer checker.

Each test builds a miniature repo in a temp dir rather than asserting against the real one, so a
rule can be exercised in isolation and the suite does not fail for unrelated reasons when the real
source tree grows.
"""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import layer_check  # noqa: E402


class Repo:
    """A throwaway source tree. `write` takes a repo-relative path and file body."""

    def __init__(self, tmp: Path):
        self.root = tmp

    def write(self, rel: str, body: str = "") -> Path:
        p = self.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(body)
        return p

    def contracts(self):
        """The contract headers every fixture needs to resolve includes against."""
        for name in ("capture_session_manager", "panorama_build_manager", "project_manager"):
            self.write(f"contracts/cpp/sphanorama/managers/{name}.h")
        for name in ("pose_engine", "registration_engine", "composition_engine"):
            self.write(f"contracts/cpp/sphanorama/engines/{name}.h")
        for name in ("camera_access", "frame_store_access", "motion_sensor_access",
                     "project_store_access"):
            self.write(f"contracts/cpp/sphanorama/resource_access/{name}.h")
        for name in ("logger", "arena", "clock"):
            self.write(f"contracts/cpp/sphanorama/utilities/{name}.h")
        self.write("contracts/cpp/sphanorama/types.h")
        return self


class LayerFixture(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.repo = Repo(Path(self._tmp.name)).contracts()

    def tearDown(self):
        self._tmp.cleanup()

    def violations(self):
        return layer_check.check(self.repo.root)

    def assertClean(self):
        v = self.violations()
        self.assertEqual(v, [], f"expected no violations, got: {[str(x) for x in v]}")

    def assertViolation(self, *, substring):
        v = self.violations()
        self.assertTrue(v, "expected a violation, found none")
        self.assertTrue(any(substring in str(x) for x in v),
                        f"expected a violation mentioning {substring!r}, got: {[str(x) for x in v]}")


class LayerRuleTest(LayerFixture):
    # -- one interface to a header is what lets the checker see this (ADR 0008) ----------------
    def test_manager_including_another_manager_is_a_violation(self):
        self.repo.write("core/src/managers/panorama_build_manager.cpp",
                        '#include "sphanorama/managers/capture_session_manager.h"\n')
        self.assertViolation(substring="capture_session_manager")

    def test_manager_including_its_own_contract_is_fine(self):
        self.repo.write("core/src/managers/panorama_build_manager.cpp",
                        '#include "sphanorama/managers/panorama_build_manager.h"\n')
        self.assertClean()

    def test_manager_may_call_engines_and_resource_access(self):
        self.repo.write("core/src/managers/panorama_build_manager.cpp",
                        '#include "sphanorama/engines/registration_engine.h"\n'
                        '#include "sphanorama/resource_access/project_store_access.h"\n')
        self.assertClean()

    # -- an implementation may include the contract it implements ------------------------------
    def test_an_implementation_directory_may_include_its_own_contract(self):
        # Implementations live in a directory named for the contract they implement, so several
        # implementations of one interface are one component. Without this the single legitimate
        # same-layer edge — implementing your own interface — would be indistinguishable from a
        # component reaching sideways.
        self.repo.write("core/src/engines/pose_engine/null_pose_engine.cpp",
                        '#include "sphanorama/engines/pose_engine.h"\n')
        self.assertClean()

    def test_two_implementations_of_one_contract_are_the_same_component(self):
        self.repo.write("core/src/engines/pose_engine/fused_pose_engine.h")
        self.repo.write("core/src/engines/pose_engine/null_pose_engine.cpp",
                        '#include "engines/pose_engine/fused_pose_engine.h"\n')
        self.assertClean()

    def test_an_implementation_still_may_not_include_a_sibling_contract(self):
        self.repo.write("core/src/engines/pose_engine/null_pose_engine.cpp",
                        '#include "sphanorama/engines/registration_engine.h"\n')
        self.assertViolation(substring="registration_engine")

    # -- engines are stateless and cannot reach upward ---------------------------------------
    def test_engine_including_a_manager_is_a_violation(self):
        self.repo.write("core/src/engines/pose_engine.cpp",
                        '#include "sphanorama/managers/capture_session_manager.h"\n')
        self.assertViolation(substring="capture_session_manager")

    def test_engine_including_another_engine_is_a_violation(self):
        self.repo.write("core/src/engines/pose_engine.cpp",
                        '#include "sphanorama/engines/registration_engine.h"\n')
        self.assertViolation(substring="registration_engine")

    # -- the one sanctioned exception (docs/03 §3.3 rule 5) ----------------------------------
    def test_engine_may_use_the_frame_store(self):
        self.repo.write("core/src/engines/composition_engine.cpp",
                        '#include "sphanorama/resource_access/frame_store_access.h"\n')
        self.assertClean()

    def test_engine_using_any_other_resource_access_is_a_violation(self):
        self.repo.write("core/src/engines/pose_engine.cpp",
                        '#include "sphanorama/resource_access/camera_access.h"\n')
        self.assertViolation(substring="camera_access")

    # -- the WASM bridge is a client, and clients call managers only ---------------------------
    def test_the_bridge_may_call_managers(self):
        self.repo.write("bridge/facade.cpp",
                        '#include "sphanorama/managers/project_manager.h"\n')
        self.assertClean()

    def test_the_bridge_may_not_reach_past_managers(self):
        # The boundary is where it is most tempting to shortcut straight to an engine, and where
        # doing so would put business logic in the one tree that cannot be tested natively.
        self.repo.write("bridge/facade.cpp", '#include "sphanorama/engines/pose_engine.h"\n')
        self.assertViolation(substring="pose_engine")

    def test_the_bridge_may_not_call_resource_access(self):
        self.repo.write("bridge/facade.cpp",
                        '#include "sphanorama/resource_access/camera_access.h"\n')
        self.assertViolation(substring="camera_access")

    def test_includes_resolve_through_the_bridge_root_too(self):
        # bridge/ is on the include path for the same reason core/src is, so a port including its
        # own header has to resolve there rather than being reported as a missing file.
        self.repo.write("bridge/resource_access/project_store_access/browser_store.h")
        self.repo.write("bridge/resource_access/project_store_access/browser_store.cpp",
                        '#include "resource_access/project_store_access/browser_store.h"\n')
        self.assertClean()

    def test_the_composition_root_may_name_every_concrete_type(self):
        # Wiring is not a business dependency. A composition root exists precisely to know which
        # implementation each contract gets, and every layer rule is about who may *call* whom.
        # The exemption is one named file, not a directory, so it cannot quietly widen.
        self.repo.write("core/src/engines/pose_engine/null_pose_engine.h")
        self.repo.write("bridge/runtime.h",
                        '#include "engines/pose_engine/null_pose_engine.h"\n')
        self.assertClean()

    def test_the_exemption_does_not_extend_to_the_rest_of_the_bridge(self):
        self.repo.write("core/src/engines/pose_engine/null_pose_engine.h")
        self.repo.write("bridge/facade.generated.cpp",
                        '#include "engines/pose_engine/null_pose_engine.h"\n')
        self.assertViolation(substring="null_pose_engine")

    def test_the_bridge_may_hold_layered_subtrees(self):
        # Browser-backed resource accesses are resource-access *layer* code that needs Emscripten,
        # and only bridge/ may reference Emscripten. So bridge/ carries layer subdirectories: a
        # port under bridge/resource_access/ is judged as resource access, not as a client.
        self.repo.write("bridge/resource_access/project_store_access/browser_store.cpp",
                        '#include "sphanorama/resource_access/project_store_access.h"\n')
        self.assertClean()

    def test_a_port_may_not_reach_sideways_any_more_than_a_native_one(self):
        self.repo.write("bridge/resource_access/project_store_access/browser_store.cpp",
                        '#include "sphanorama/resource_access/camera_access.h"\n')
        self.assertViolation(substring="camera_access")

    def test_a_port_may_not_call_a_manager(self):
        self.repo.write("bridge/resource_access/project_store_access/browser_store.cpp",
                        '#include "sphanorama/managers/project_manager.h"\n')
        self.assertViolation(substring="project_manager")

    def test_bridge_tests_are_not_layer_checked(self):
        self.repo.write("bridge/test/facade_test.cpp",
                        '#include "sphanorama/engines/pose_engine.h"\n')
        self.assertClean()

    # -- resource access is a leaf, with one exception -----------------------------------------
    def test_resource_access_reaching_sideways_is_a_violation(self):
        self.repo.write("core/src/resource_access/frame_store_access.cpp",
                        '#include "sphanorama/resource_access/project_store_access.h"\n')
        self.assertViolation(substring="project_store_access")

    def test_a_port_that_produces_pixels_may_use_the_frame_store(self):
        # ICameraAccess::PeekPreviewFrame returns a FrameRef, which is a handle into the store —
        # so every implementation of it has to reach the store. Not a browser quirk: the fake
        # does the same. See ADR 0021.
        self.repo.write("core/src/resource_access/camera_access.cpp",
                        '#include "sphanorama/resource_access/frame_store_access.h"\n')
        self.assertClean()

    def test_the_frame_store_exception_does_not_open_the_layer_generally(self):
        self.repo.write("core/src/resource_access/camera_access.cpp",
                        '#include "sphanorama/resource_access/motion_sensor_access.h"\n')
        self.assertViolation(substring="motion_sensor_access")

    def test_utilities_may_not_reach_business_logic(self):
        self.repo.write("core/src/utilities/logger.cpp",
                        '#include "sphanorama/engines/pose_engine.h"\n')
        self.assertViolation(substring="pose_engine")

    # -- things everyone is allowed to do -----------------------------------------------------
    def test_everyone_may_include_types_and_utilities(self):
        for path in ("core/src/engines/pose_engine.cpp",
                     "core/src/managers/project_manager.cpp",
                     "core/src/resource_access/camera_access.cpp",
                     "bridge/facade.cpp"):
            self.repo.write(path, '#include "sphanorama/types.h"\n'
                                  '#include "sphanorama/utilities/logger.h"\n')
        self.assertClean()

    def test_standard_library_includes_are_ignored(self):
        self.repo.write("core/src/engines/pose_engine.cpp",
                        "#include <vector>\n#include <cmath>\n")
        self.assertClean()

    def test_component_private_header_in_the_components_own_subdir_is_fine(self):
        # Private headers live under a directory named for the component, so "same component"
        # stays decidable from the path alone.
        self.repo.write("core/src/engines/pose_engine/detail.h")
        self.repo.write("core/src/engines/pose_engine.cpp",
                        '#include "pose_engine/detail.h"\n')
        self.assertClean()

    def test_reaching_into_a_sibling_components_private_header_is_a_violation(self):
        # Without this, two managers sharing a directory could couple through a relative include
        # and never touch each other's contract header — invisible to a contract-level check.
        self.repo.write("core/src/managers/capture_session_manager/detail.h")
        self.repo.write("core/src/managers/panorama_build_manager.cpp",
                        '#include "capture_session_manager/detail.h"\n')
        self.assertViolation(substring="detail.h")

    def test_includes_resolve_through_the_core_source_root(self):
        # core/src is an include root, so "utilities/arena.h" from anywhere in the core means the
        # concrete utility, not a file beside the includer.
        self.repo.write("core/src/utilities/arena.h")
        self.repo.write("core/src/managers/project_manager.cpp",
                        '#include "utilities/arena.h"\n')
        self.assertClean()

    def test_a_root_relative_include_of_another_component_is_still_a_violation(self):
        # Without root-relative resolution this edge would be invisible: an engine could reach a
        # manager's concrete class without ever naming its contract header.
        self.repo.write("core/src/managers/capture_session_manager.h")
        self.repo.write("core/src/engines/pose_engine.cpp",
                        '#include "managers/capture_session_manager.h"\n')
        self.assertViolation(substring="capture_session_manager")

    def test_include_that_resolves_nowhere_is_reported(self):
        self.repo.write("core/src/engines/pose_engine.cpp",
                        '#include "sphanorama/engines/does_not_exist.h"\n')
        self.assertViolation(substring="does_not_exist")


class EveryIncludeIsSeenTest(LayerFixture):
    """The compiler accepts more spellings than the usual one, and so does an edge hidden in them."""

    def test_an_angle_include_of_a_contract_is_judged(self):
        self.repo.write("core/src/engines/pose_engine.cpp",
                        "#include <sphanorama/managers/project_manager.h>\n")
        self.assertViolation(substring="project_manager")

    def test_an_angle_include_through_the_core_source_root_is_judged(self):
        self.repo.write("core/src/managers/project_manager.h")
        self.repo.write("core/src/engines/pose_engine.cpp",
                        "#include <managers/project_manager.h>\n")
        self.assertViolation(substring="project_manager")

    def test_spaces_around_the_directive_change_nothing(self):
        for line in ('#include"{}"', "#include<{}>", '#  include\t"{}"', '  # include "{}"'):
            with self.subTest(line=line):
                self.repo.write("core/src/engines/pose_engine.cpp",
                                line.format("sphanorama/managers/project_manager.h") + "\n")
                self.assertViolation(substring="project_manager")

    def test_every_cpp_suffix_is_read(self):
        for suffix in ("h", "hh", "hpp", "hxx", "inl", "ipp", "tpp", "inc", "c", "cc", "cpp", "cxx"):
            with self.subTest(suffix=suffix):
                path = self.repo.write(f"core/src/engines/pose_engine/detail.{suffix}",
                                       '#include "sphanorama/managers/project_manager.h"\n')
                self.assertViolation(substring=f"detail.{suffix}")
                path.unlink()

    def test_a_path_that_climbs_is_judged_by_where_it_lands(self):
        self.repo.write("core/src/managers/capture_session_manager/detail.h")
        self.repo.write("core/src/managers/project_manager/x.h")
        self.repo.write("core/src/managers/project_manager.cpp",
                        "#include <managers/project_manager/../capture_session_manager/detail.h>\n")
        self.assertViolation(substring="capture_session_manager")

    def test_the_line_reported_is_the_line_of_the_include(self):
        self.repo.write("core/src/engines/pose_engine.cpp",
                        '#include <cmath>\n\n\n#include "sphanorama/managers/project_manager.h"\n')
        self.assertViolation(substring="pose_engine.cpp:4:")


class NothingIsReachedThroughAnUnlayeredFileTest(LayerFixture):
    """A file no rule reads would carry any edge at all, so layered code may not include one."""

    def test_a_directory_of_the_core_that_is_no_layer(self):
        self.repo.write("core/src/detail/shortcut.h",
                        '#include "sphanorama/managers/project_manager.h"\n')
        self.repo.write("core/src/engines/pose_engine.cpp", '#include "detail/shortcut.h"\n')
        self.assertViolation(substring="shortcut.h")

    def test_a_test_header(self):
        self.repo.write("core/test/support/rig.h")
        self.repo.write("core/src/engines/pose_engine.cpp",
                        '#include "../../test/support/rig.h"\n')
        self.assertViolation(substring="rig.h")

    def test_a_bridge_test_header(self):
        self.repo.write("bridge/test/rig.h")
        self.repo.write("bridge/facade.cpp", '#include "test/rig.h"\n')
        self.assertViolation(substring="rig.h")

    def test_the_composition_root_from_the_core(self):
        # It names every concrete type, so including it reaches every layer at once.
        self.repo.write("bridge/runtime.h")
        self.repo.write("core/src/engines/pose_engine.cpp", '#include "runtime.h"\n')
        self.assertViolation(substring="runtime.h")

    def test_the_composition_root_from_a_port(self):
        self.repo.write("bridge/runtime.h")
        self.repo.write("bridge/resource_access/camera_access/browser_camera.cpp",
                        '#include "runtime.h"\n')
        self.assertViolation(substring="runtime.h")

    def test_the_bridge_itself_may_hold_the_runtime(self):
        self.repo.write("bridge/runtime.h")
        self.repo.write("bridge/module.cpp", '#include "runtime.h"\n')
        self.assertClean()


class ContractHeaderTest(LayerFixture):
    """Contract headers are subject to the same rules as the code implementing them."""

    def test_an_engine_contract_may_not_depend_on_a_manager_contract(self):
        self.repo.write("contracts/cpp/sphanorama/engines/pose_engine.h",
                        '#include "sphanorama/managers/project_manager.h"\n')
        self.assertTrue(layer_check.check(self.repo.root))

    def test_types_header_may_not_depend_on_any_interface(self):
        self.repo.write("contracts/cpp/sphanorama/types.h",
                        '#include "sphanorama/utilities/logger.h"\n')
        self.assertTrue(layer_check.check(self.repo.root))

    def test_a_header_of_value_types_may_not_depend_on_any_interface(self):
        self.repo.write("contracts/cpp/sphanorama/types/frames.h",
                        '#include "sphanorama/utilities/logger.h"\n')
        self.assertTrue(layer_check.check(self.repo.root))

    def test_any_layer_may_include_a_header_of_value_types(self):
        self.repo.write("contracts/cpp/sphanorama/types/frames.h", "#pragma once\n")
        for path in ("core/src/engines/pose_engine/x.cpp", "core/src/managers/project_manager.cpp"):
            self.repo.write(path, '#include "sphanorama/types/frames.h"\n')
        self.assertEqual(layer_check.check(self.repo.root), [])


class NoBrowserInTheCoreTest(LayerFixture):
    """The core compiles without a browser; bridge/ is the one C++ tree that knows of one."""

    def test_every_way_of_knowing_about_the_browser_is_refused(self):
        for line in ("#include <emscripten/bind.h>", "#ifdef __EMSCRIPTEN__",
                     "EM_ASM({ console.log(1); });", "MAIN_THREAD_EM_ASM({});",
                     "EM_JS(int, f, (), { return 1; });", "#if defined(__wasm_simd128__)",
                     "// on emscripten this differs"):
            with self.subTest(line=line):
                self.repo.write("core/src/engines/pose_engine.cpp", f"#include <cmath>\n{line}\n")
                self.assertViolation(substring="pose_engine.cpp:2:")

    def test_the_contracts_and_the_core_tests_are_held_to_it(self):
        for path in ("contracts/cpp/sphanorama/engines/pose_engine.h", "core/test/pose_test.cpp",
                     "core/src/engines/pose_engine/detail.inl"):
            with self.subTest(path=path):
                file = self.repo.write(path, "#ifdef __EMSCRIPTEN__\n#endif\n")
                self.assertViolation(substring=path)
                file.write_text("")

    def test_the_bridge_may_know(self):
        self.repo.write("bridge/module.cpp", "#include <emscripten/bind.h>\nEM_ASM({});\n")
        self.assertClean()


class PageTest(unittest.TestCase):
    """shell/src: clients reach the core through the bridge, and never a resource access."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.repo = Repo(Path(self._tmp.name))
        for path in ("contracts/ts/contracts.d.ts", "shell/src/access/camera.ts",
                     "shell/src/access/result.ts", "shell/src/bridge/core.ts",
                     "shell/src/bridge/stores.ts", "shell/src/bridge/worker.ts",
                     "shell/src/clients/spherical.ts", "shell/src/clients/capture/status.ts",
                     "shell/src/clients/capture/capture.css", "shell/src/text.ts",
                     "shell/src/main.ts", "tools/helper.mjs"):
            self.repo.write(path)

    def tearDown(self):
        self._tmp.cleanup()

    def judged(self, path, body):
        self.repo.write(path, body + "\n")
        return [str(v) for v in layer_check.check(self.repo.root)]

    def assertRefused(self, path, body, substring):
        found = self.judged(path, body)
        self.assertEqual(len(found), 1, found)
        self.assertIn(substring, found[0])

    CLIENT = "shell/src/clients/capture/resume.ts"

    def test_a_client_may_not_import_a_resource_access(self):
        self.assertRefused(self.CLIENT, "import { open } from '../../access/camera';", "camera")

    def test_a_type_is_an_edge_too(self):
        self.assertRefused(self.CLIENT, "import type { Status } from '../../access/result';",
                           "result")

    def test_every_spelling_of_an_import_is_judged(self):
        for body in ("import '../../access/camera';",
                     'import {\n  open,\n  close,\n} from "../../access/camera";',
                     "export * from '../../access/camera';",
                     "export type { Status } from '../../access/camera.ts';",
                     "const c = await import('../../access/camera');",
                     "const c = await import(/* @vite-ignore */ '../../access/camera');",
                     "type C = import('../../access/camera').Camera;",
                     "new Worker(new URL('../../access/camera.ts', import.meta.url));",
                     "import a from './status'; import b from '../../access/camera';",
                     "import {\n  a, // the page's half; not all\n} from '../../access/camera';",
                     "/* why */ import { a } from '../../access/camera';",
                     "const c = await import(\n  // the page's\n  '../../access/camera');",
                     "import c = require('../../access/camera');",
                     "const u = 'https://a.b'; import c from '../../access/camera';",
                     "const b = u.replace(/\\/*$/, '');\nimport('../../access/camera');\n/** Next. */",
                     "const s = /[/*]/.test(u);\nimport('../../access/camera');\n/** Next. */"):
            with self.subTest(body=body):
                self.assertRefused(self.CLIENT, body, "camera")

    def test_an_import_in_a_comment_is_not_one(self):
        self.assertEqual(self.judged(self.CLIENT, "/** As `import('./gone')` would. */\n"
                                                  "// import '../../access/camera';"), [])
        self.assertEqual(self.judged(self.CLIENT, "call(1, /* import('../../access/camera') */ 2);\n"
                                                  "const half = (a) / 2; // import('./gone')"), [])

    def test_a_client_may_import_what_it_needs(self):
        self.assertEqual(self.judged(
            self.CLIENT,
            "import type { Result } from '../../../../contracts/ts/contracts';\n"
            "import type { Core } from '../../bridge/core';\n"
            "import { aim } from '../spherical';\n"
            "import { say } from './status';\n"
            "import { words } from '../../text';\n"
            "import './capture.css';\n"
            "import styles from './capture.css?inline';\n"
            "import { test } from 'a-package';"), [])

    def test_a_client_may_not_import_the_files_that_wire_the_page(self):
        # Each holds the resource accesses, so importing one is a way round the rule above.
        for name in ("../../main", "../../bridge/stores", "../../bridge/worker"):
            with self.subTest(name=name):
                self.assertRefused(self.CLIENT, f"import {{ x }} from '{name}';", name[6:])

    def test_a_shared_module_may_not_carry_the_edge(self):
        self.assertRefused("shell/src/text.ts", "export * from './access/result';", "result")

    def test_nothing_reaches_out_of_the_page_but_to_the_contracts(self):
        self.assertRefused(self.CLIENT, "import { x } from '../../../../tools/helper.mjs';",
                           "helper")

    def test_a_resource_access_may_not_reach_up(self):
        for target in ("../clients/spherical", "../bridge/core"):
            with self.subTest(target=target):
                self.assertRefused("shell/src/access/motion.ts",
                                   f"import {{ x }} from '{target}';", target[3:])

    def test_a_resource_access_may_share_with_its_neighbours(self):
        self.assertEqual(self.judged("shell/src/access/motion.ts",
                                     "import { ok } from './result';"), [])

    def test_the_bridge_may_hold_an_access_but_not_a_client(self):
        self.assertEqual(self.judged("shell/src/bridge/protocol.ts",
                                     "import type { Camera } from '../access/camera';"), [])
        self.assertRefused("shell/src/bridge/protocol.ts",
                           "import { aim } from '../clients/spherical';", "spherical")

    def test_the_page_wiring_may_name_everything(self):
        self.assertEqual(self.judged("shell/src/main.ts",
                                     "import { open } from './access/camera';\n"
                                     "import { aim } from './clients/spherical';"), [])

    def test_a_unit_test_may_import_anything(self):
        self.assertEqual(self.judged("shell/src/clients/capture/resume.test.ts",
                                     "import { open } from '../../access/camera';"), [])

    def test_an_import_that_resolves_nowhere_is_reported(self):
        self.assertRefused(self.CLIENT, "import { x } from './gone';", "gone")


class CommandLineTest(unittest.TestCase):
    """CI depends on the exit code, so it is part of the contract."""

    def run_cli(self, root):
        return subprocess.run(
            [sys.executable, str(Path(__file__).parent / "layer_check.py"), str(root)],
            capture_output=True, text=True)

    def test_exit_zero_and_quiet_on_a_clean_tree(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Repo(Path(tmp)).contracts()
            repo.write("core/src/managers/project_manager.cpp",
                       '#include "sphanorama/types.h"\n')
            r = self.run_cli(repo.root)
            self.assertEqual(r.returncode, 0, r.stderr)

    def test_exit_nonzero_and_names_the_offending_edge(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Repo(Path(tmp)).contracts()
            repo.write("core/src/engines/pose_engine.cpp",
                       '#include "sphanorama/managers/project_manager.h"\n')
            r = self.run_cli(repo.root)
            self.assertNotEqual(r.returncode, 0)
            self.assertIn("pose_engine.cpp", r.stdout + r.stderr)
            self.assertIn("project_manager", r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
