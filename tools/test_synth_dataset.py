#!/usr/bin/env python3
"""Tests for the synthetic dataset renderer.

Phase 2's accuracy is measured against the rotations this tool writes down, so a renderer that is
subtly wrong shows no defect: it certifies the wrong answer. Two cases carry most of the weight.

`test_distortion_terms_are_opencvs_in_opencvs_order` and the table beside it pin the lens to
decimals worked by hand from the published Brown-Conrady form, which the C++ suite asserts too. The
tool implements the lens itself rather than calling the core (ADR 0050), so an outside number is
what makes their agreement mean anything.

`test_every_rendered_pixel_lands_where_its_own_ray_points` renders a panorama whose colour encodes
the direction it stands for, so every rendered pixel carries its own ground truth.
"""
from __future__ import annotations

import contextlib
import io
import itertools
import json
import math
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import synth_dataset  # noqa: E402
from synth_dataset import (  # noqa: E402
    _checkerboard_panorama,
    _ring_of_poses,
    _to_bytes,
    defined_at,
    direction_to_equirect,
    distort_at,
    Intrinsics,
    inverts_along_the_ray,
    lens_from_fov,
    Pose,
    project,
    radial_map_increases_up_to,
    read_panorama,
    render_frame,
    sample_equirect,
    unproject,
    write_dataset,
)


def phone_lens() -> Intrinsics:
    return lens_from_fov(66.0, 50.0, 320, 240)


def bent(lens: Intrinsics, **coefficients) -> Intrinsics:
    """The same lens with these distortion coefficients."""
    return Intrinsics(**{**lens.__dict__, **coefficients})


def pixel_centres(lens: Intrinsics) -> np.ndarray:
    us, vs = np.meshgrid(np.arange(lens.width) + 0.5, np.arange(lens.height) + 0.5, indexing="xy")
    return np.stack([us.ravel(), vs.ravel()], axis=-1)


def run_the_tool(*argv) -> int:
    held = sys.argv
    sys.argv = ["synth_dataset.py", *argv]
    try:
        return synth_dataset.main()
    finally:
        sys.argv = held


@contextlib.contextmanager
def counting_renders():
    """How many frames were rendered, which says whether a refusal came before the work."""
    rendered = {"n": 0}
    honest = synth_dataset.render_frame

    def count(*args, **kwargs):
        rendered["n"] += 1
        return honest(*args, **kwargs)

    synth_dataset.render_frame = count
    try:
        yield rendered
    finally:
        synth_dataset.render_frame = honest


def direction_encoded_panorama(width: int = 512, height: int = 256) -> np.ndarray:
    """A panorama whose pixel value *is* the direction that pixel represents.

    One component of the unit direction per channel, in [-1, 1]: read a rendered pixel and you have
    the world direction the camera was looking along when it drew it, to within the sampling error.
    """
    v, u = np.meshgrid(np.arange(height), np.arange(width), indexing="ij")
    longitude = (u + 0.5) / width * 2.0 * math.pi - math.pi
    latitude = math.pi / 2.0 - (v + 0.5) / height * math.pi
    x = np.cos(latitude) * np.sin(longitude)
    y = np.sin(latitude)
    z = -np.cos(latitude) * np.cos(longitude)
    return np.stack([x, y, z], axis=-1)


def worst_angle_deg(a: np.ndarray, b: np.ndarray) -> float:
    """The largest angle between corresponding directions, in degrees."""
    a = a / np.linalg.norm(a, axis=-1, keepdims=True)
    b = b / np.linalg.norm(b, axis=-1, keepdims=True)
    return float(np.degrees(np.max(np.arccos(np.clip(np.sum(a * b, axis=-1), -1.0, 1.0)))))


class LensFromFieldOfView(unittest.TestCase):
    def test_the_focal_lengths_are_the_half_angle_tangents(self):
        lens = lens_from_fov(90.0, 60.0, 800, 400)
        self.assertAlmostEqual(lens.fx, 400.0 / math.tan(math.radians(45.0)), places=9)
        self.assertAlmostEqual(lens.fy, 200.0 / math.tan(math.radians(30.0)), places=9)
        self.assertAlmostEqual(lens.cx, 400.0)
        self.assertAlmostEqual(lens.cy, 200.0)

    def test_the_principal_point_is_the_centre_not_the_last_pixel(self):
        # width/2, as the core has it, and not OpenCV's (width-1)/2: half a pixel.
        lens = lens_from_fov(66.0, 50.0, 320, 240)
        self.assertEqual(lens.cx, 160.0)
        self.assertEqual(lens.cy, 120.0)

    def test_a_lens_wider_than_a_rectilinear_one_can_be_is_refused(self):
        for horizontal, vertical in ((180.0, 50.0), (50.0, 180.0), (200.0, 50.0), (0.0, 50.0)):
            with self.assertRaises(ValueError):
                lens_from_fov(horizontal, vertical, 320, 240)


class Projection(unittest.TestCase):
    # (k1, k2, k3, p1, p2, xn, yn, xd, yd, dxdx, dydy, cross), worked from the published
    # Brown-Conrady form and its derivative in exact decimal arithmetic, calling neither
    # implementation. The C++ suite's `Project.MeetsTheDatasetGeneratorAcrossLensFamilies` asserts
    # this same table. The Jacobian columns decide where the fold is.
    DISTORTION_TABLE = (
        # no distortion
        (0.0, 0.0, 0.0, 0.0, 0.0, 0.3, 0.2, 0.3000000000, 0.2000000000, 1.0000000000, 1.0000000000, 0.0000000000),
        (0.0, 0.0, 0.0, 0.0, 0.0, -0.45, 0.12, -0.4500000000, 0.1200000000, 1.0000000000, 1.0000000000, 0.0000000000),
        (0.0, 0.0, 0.0, 0.0, 0.0, 0.05, -0.55, 0.0500000000, -0.5500000000, 1.0000000000, 1.0000000000, 0.0000000000),
        # typical phone
        (-0.28, 0.09, 0.0, 0.002, -0.003, 0.3, 0.2, 0.2888463000, 0.1930842000, 0.9143330000, 0.9451930000, -0.0307920000),
        (-0.28, 0.09, 0.0, 0.002, -0.003, -0.45, 0.12, -0.4266576472, 0.1140356526, 0.8544941149, 0.9407025145, 0.0235034640),
        (-0.28, 0.09, 0.0, 0.002, -0.003, 0.05, -0.55, 0.0451086125, -0.5056497375, 0.9187467500, 0.7798867500, 0.0158805000),
        # strong barrel
        (-0.5, 0.25, -0.05, 0.0, 0.0, 0.3, 0.2, 0.2817345450, 0.1878230300, 0.8603588500, 0.9041123500, -0.0525042000),
        (-0.5, 0.25, -0.05, 0.0, 0.0, -0.45, 0.12, -0.4062605368, 0.1083361431, 0.7413654221, 0.8913213158, 0.0430495389),
        (-0.5, 0.25, -0.05, 0.0, 0.0, 0.05, -0.55, 0.0434668809, -0.4781356903, 0.8675303500, 0.6506581000, 0.0198799562),
        # pincushion
        (0.3, 0.1, 0.01, -0.001, 0.002, 0.3, 0.2, 0.3127135910, 0.2081723940, 1.1026832300, 1.0668325300, 0.0393808400),
        (0.3, 0.1, 0.01, -0.001, 0.002, -0.45, 0.12, -0.4800926713, 0.1279234924, 1.2038771071, 1.0772865943, -0.0358574678),
        (0.3, 0.1, 0.01, -0.001, 0.002, 0.05, -0.55, 0.0557293113, -0.6066174244, 1.1046051800, 1.3246796300, -0.0223084912),
        # tangential heavy
        (-0.1, 0.0, 0.0, 0.05, 0.07, 0.3, 0.2, 0.3238000000, 0.2163000000, 1.1150000000, 1.0810000000, 0.0460000000),
        (-0.1, 0.0, 0.0, 0.05, 0.07, -0.45, 0.12, -0.4021065000, 0.1221222000, 0.7608100000, 0.9484300000, -0.0174000000),
        (-0.1, 0.0, 0.0, 0.05, 0.07, 0.05, -0.55, 0.0674250000, -0.4915750000, 0.9350000000, 0.7510000000, -0.0665000000),
    )

    def test_the_distortion_matches_the_core_across_lens_families(self):
        """Fifteen points over five lens families: every sign quadrant, and radii where k3 matters."""
        for k1, k2, k3, p1, p2, xn, yn, xd, yd, dxdx, dydy, cross in self.DISTORTION_TABLE:
            lens = bent(lens_from_fov(66.0, 50.0, 64, 48), k1=k1, k2=k2, k3=k3, p1=p1, p2=p2)
            at = distort_at(lens, np.array([xn]), np.array([yn]))
            where = f"k1={k1} k2={k2} k3={k3} p1={p1} p2={p2} at ({xn}, {yn})"
            for name, expected in (("x", xd), ("y", yd), ("dxdx", dxdx), ("dydy", dydy),
                                   ("cross", cross)):
                self.assertAlmostEqual(float(getattr(at, name)[0]), expected, places=9,
                                       msg=f"{name} for {where}")

    def test_distortion_terms_are_opencvs_in_opencvs_order(self):
        # The same point and decimals as the C++ suite's
        # Project.TheDistortionTermsAreOpenCVsInOpenCVsOrder, through `project` rather than under
        # it. A k2/k3 swap moves xd by 7.5e-05 and a p1/p2 swap by 3.8e-03, against 1e-9 here.
        lens = bent(phone_lens(), k1=0.1, k2=0.02, k3=0.003, p1=0.05, p2=0.07)

        # yn is the negated camera-space y, so this direction has xn = 0.3 and yn = 0.2 exactly.
        u, v, valid = project(lens, np.array([[0.3, -0.2, -1.0]]))

        self.assertTrue(bool(valid[0]))
        self.assertAlmostEqual((u[0] - lens.cx) / lens.fx, 0.3317033773, places=9)
        self.assertAlmostEqual((v[0] - lens.cy) / lens.fy, 0.2215689182, places=9)

    def test_the_optical_axis_lands_on_the_principal_point(self):
        lens = phone_lens()
        u, v, valid = project(lens, np.array([[0.0, 0.0, -1.0]]))
        self.assertTrue(bool(valid[0]))
        self.assertAlmostEqual(u[0], lens.cx, places=9)
        self.assertAlmostEqual(v[0], lens.cy, places=9)

    def test_the_worlds_up_is_the_images_down(self):
        lens = phone_lens()
        u, v, _ = project(lens, np.array([[0.0, 0.3, -1.0]]))
        self.assertLess(v[0], lens.cy)
        u_right, _, _ = project(lens, np.array([[0.3, 0.0, -1.0]]))
        self.assertGreater(u_right[0], lens.cx)

    def test_a_direction_at_or_behind_the_optical_plane_has_no_image(self):
        lens = phone_lens()
        _, _, valid = project(lens, np.array([[0.0, 0.0, 0.0],
                                              [0.0, 0.0, 1.0],
                                              [1.0, 0.0, 0.0]]))
        self.assertFalse(valid.any())

    def test_projection_and_unprojection_are_inverse(self):
        lens = bent(phone_lens(), k1=-0.28, k2=0.09, p1=0.001, p2=-0.002)
        us, vs = np.meshgrid(np.linspace(5, 315, 24), np.linspace(5, 235, 18), indexing="ij")
        pixels = np.stack([us.ravel(), vs.ravel()], axis=-1)

        directions, valid = unproject(lens, pixels)
        self.assertTrue(valid.all(), "an in-frame pixel had no direction")

        back_u, back_v, back_valid = project(lens, directions)
        self.assertTrue(back_valid.all())
        np.testing.assert_allclose(back_u, pixels[:, 0], atol=1e-6)
        np.testing.assert_allclose(back_v, pixels[:, 1], atol=1e-6)

    def test_unprojected_directions_are_unit(self):
        lens = phone_lens()
        pixels = np.array([[0.0, 0.0], [319.0, 239.0], [160.0, 120.0], [12.0, 200.0]])
        directions, valid = unproject(lens, pixels)
        self.assertTrue(valid.all())
        np.testing.assert_allclose(np.linalg.norm(directions, axis=-1), 1.0, atol=1e-12)


class ALensHasToBeALens(unittest.TestCase):
    def test_a_default_intrinsics_is_refused_by_both_directions(self):
        # With no focal length the whole world maps to pixel (0, 0), and a constant map is its own
        # inverse, so nothing in the arithmetic would notice.
        with self.assertRaises(ValueError):
            project(Intrinsics(), np.array([[0.0, 0.0, -1.0]]))
        with self.assertRaises(ValueError):
            unproject(Intrinsics(), np.array([[0.0, 0.0]]))

    def test_a_lens_with_no_focal_length_or_no_size_is_refused(self):
        base = lens_from_fov(66.0, 50.0, 320, 240)
        for broken in ({"fx": 0.0}, {"fy": -1.0}, {"width": 0}, {"height": -4},
                       {"fx": float("nan")}, {"k1": float("inf")}):
            lens = Intrinsics(**{**base.__dict__, **broken})
            with self.assertRaises(ValueError, msg=str(broken)):
                project(lens, np.array([[0.0, 0.0, -1.0]]))

    def test_a_direction_that_is_not_a_measurement_has_no_pixel(self):
        # An infinite depth divides to the principal point, the most plausible wrong answer.
        lens = lens_from_fov(66.0, 50.0, 320, 240)
        _, _, valid = project(lens, np.array([[0.0, 0.0, -float("inf")],
                                              [float("nan"), 0.0, -1.0],
                                              [0.0, float("inf"), -1.0]]))
        self.assertFalse(valid.any())

    def test_a_refused_row_carries_no_number_that_reads_as_an_answer(self):
        lens = lens_from_fov(66.0, 50.0, 64, 48)
        u, v, valid = project(lens, np.array([[0.0, 0.0, 1.0], [0.0, 0.0, -1.0]]))
        self.assertEqual(valid.tolist(), [False, True])
        self.assertTrue(np.isnan(u[0]) and np.isnan(v[0]))

        folding = bent(lens, k1=-1.0, k2=0.3)
        directions, valid = unproject(folding, pixel_centres(folding))
        self.assertFalse(valid.all(), "the arrangement must refuse something")
        self.assertTrue(np.isnan(directions[~valid]).all())
        self.assertTrue(np.isfinite(directions[valid]).all())


class Rotation(unittest.TestCase):
    """`Pose.rotate` against numbers worked out from the right-hand rule and written down.

    Every other test works out what it expects by calling `rotate`, so an identity in its place would
    satisfy them all: a truth file naming three rotations beside three identical frames.
    """

    def test_a_quarter_turn_about_each_axis_sends_forward_where_it_should(self):
        quarter = math.pi / 2.0
        forward = np.array([[0.0, 0.0, -1.0]])

        # About +Y, forward swings to the left of the world frame, which is -X.
        np.testing.assert_allclose(
            Pose.from_axis_angle((0.0, 1.0, 0.0), quarter).rotate(forward),
            [[-1.0, 0.0, 0.0]], atol=1e-12)
        # About +X, forward lifts to +Y.
        np.testing.assert_allclose(
            Pose.from_axis_angle((1.0, 0.0, 0.0), quarter).rotate(forward),
            [[0.0, 1.0, 0.0]], atol=1e-12)
        # About +Z, forward is on the axis and does not move.
        np.testing.assert_allclose(
            Pose.from_axis_angle((0.0, 0.0, 1.0), quarter).rotate(forward),
            [[0.0, 0.0, -1.0]], atol=1e-12)

    def test_a_quarter_turn_about_each_axis_sends_right_where_it_should(self):
        quarter = math.pi / 2.0
        right = np.array([[1.0, 0.0, 0.0]])

        np.testing.assert_allclose(
            Pose.from_axis_angle((0.0, 1.0, 0.0), quarter).rotate(right),
            [[0.0, 0.0, -1.0]], atol=1e-12)      # right swings to forward
        np.testing.assert_allclose(
            Pose.from_axis_angle((0.0, 0.0, 1.0), quarter).rotate(right),
            [[0.0, 1.0, 0.0]], atol=1e-12)       # right lifts to up
        np.testing.assert_allclose(
            Pose.from_axis_angle((1.0, 0.0, 0.0), quarter).rotate(right),
            [[1.0, 0.0, 0.0]], atol=1e-12)       # right is on the axis

    def test_a_half_turn_reverses_the_two_axes_it_is_not_about(self):
        half = Pose.from_axis_angle((0.0, 1.0, 0.0), math.pi)
        np.testing.assert_allclose(
            half.rotate(np.array([[0.0, 0.0, -1.0], [1.0, 0.0, 0.0], [0.0, 1.0, 0.0]])),
            [[0.0, 0.0, 1.0], [-1.0, 0.0, 0.0], [0.0, 1.0, 0.0]], atol=1e-12)

    def test_composition_applies_the_second_rotation_in_the_first_ones_frame(self):
        # Axes with every component non-zero, so no term of the product is multiplied by zero.
        a = Pose.from_axis_angle((0.3, 0.8, -0.5), 0.9)
        b = Pose.from_axis_angle((-0.6, 0.2, 0.7), 1.3)
        vectors = np.array([[0.0, 0.0, -1.0], [0.3, 0.5, -0.8], [1.0, 0.0, 0.0]])
        np.testing.assert_allclose(a.then(b).rotate(vectors), a.rotate(b.rotate(vectors)),
                                   atol=1e-12)
        self.assertGreater(float(np.max(np.abs(a.then(b).rotate(vectors)
                                               - b.then(a).rotate(vectors)))), 0.1)

    def test_an_azimuth_turns_about_up_and_an_elevation_lifts_toward_it(self):
        # Both at once is the case that sees the composition order: with either at zero the two
        # orders agree. Elevation 45 lifts forward to (0, sin 45, -cos 45), and an azimuth of 90
        # then swings that to -X.
        root_half = math.sqrt(0.5)
        for azimuth, elevation, expected in ((90.0, 0.0, [-1.0, 0.0, 0.0]),
                                             (0.0, 90.0, [0.0, 1.0, 0.0]),
                                             (90.0, 45.0, [-root_half, root_half, 0.0])):
            forward = Pose.from_azimuth_elevation(azimuth, elevation).rotate(
                np.array([[0.0, 0.0, -1.0]]))
            np.testing.assert_allclose(forward, [expected], atol=1e-12,
                                       err_msg=f"({azimuth}, {elevation})")

    def test_a_quaternion_off_unit_still_names_its_own_rotation(self):
        # Not normalised, one percent off unit turns a direction 0.69 degrees out: more than the
        # dataset exists to measure.
        exact = Pose.from_axis_angle((0.3, 0.8, -0.5), 0.9)
        scaled = Pose(exact.w * 1.01, exact.x * 1.01, exact.y * 1.01, exact.z * 1.01)
        vectors = np.array([[0.0, 0.0, -1.0], [1.0, 0.0, 0.0], [0.2, -0.7, -0.4]])

        np.testing.assert_allclose(scaled.rotate(vectors), exact.rotate(vectors), atol=1e-12)

    def test_a_half_turn_too_large_or_too_small_to_square_is_still_a_half_turn(self):
        # Squaring 1e200 is infinite and 1e-200 is zero, and either norm turns this into the
        # identity while the truth file says the camera was turned over.
        for name, pose in (("huge", Pose(0.0, 1e200, 0.0, 0.0)),
                           ("tiny", Pose(0.0, 1e-200, 0.0, 0.0))):
            np.testing.assert_allclose(pose.rotate(np.array([[0.0, 0.0, -1.0]])), [[0.0, 0.0, 1.0]],
                                       atol=1e-12, err_msg=name)


class TheRotationConventionMeetsTheCore(unittest.TestCase):
    """The twin of `FromAzimuthElevation.MeetsTheDatasetGeneratorAtNumbersNeitherDerived`.

    A dataset in the wrong rotation convention registers wrong in exactly the compensating way and
    scores perfect. So both suites assert these decimals, worked from the right-hand rule: a yaw
    about +Y and then a pitch about +X in the yawed frame sends forward to
    (-cos el * sin az, sin el, -cos el * cos az) and +X to (cos az, 0, -sin az). The second is what
    sees a roll the first cannot.
    """

    CASES = (
        (37.0, -12.0,
         (-0.5886639210, -0.2079116908, -0.7811834080),
         (0.7986355100, 0.0000000000, -0.6018150232)),
        (120.0, 40.0,
         (-0.6634139482, 0.6427876097, 0.3830222216),
         (-0.5000000000, 0.0000000000, -0.8660254038)),
        (250.0, -63.0,
         (0.4266115225, -0.8910065242, 0.1552738958),
         (-0.3420201433, 0.0000000000, 0.9396926208)),
    )

    def test_from_azimuth_elevation_meets_the_core_at_numbers_neither_derived(self):
        for azimuth, elevation, forward, right in self.CASES:
            pose = Pose.from_azimuth_elevation(azimuth, elevation)
            axes = pose.rotate(np.array([[0.0, 0.0, -1.0], [1.0, 0.0, 0.0]]))
            np.testing.assert_allclose(axes[0], forward, atol=1e-9,
                                       err_msg=f"forward at ({azimuth}, {elevation})")
            np.testing.assert_allclose(axes[1], right, atol=1e-9,
                                       err_msg=f"right at ({azimuth}, {elevation})")

    def test_the_ring_the_cli_writes_uses_that_convention(self):
        # At a non-zero elevation, where the pitch is not the identity, and with signs, which a
        # separation in degrees does not have.
        elevation = 20.0
        poses = _ring_of_poses(6, elevation)
        self.assertEqual(len(poses), 6)
        for index, pose in enumerate(poses):
            a, e = math.radians(360.0 * index / 6), math.radians(elevation)
            got = pose.rotate(np.array([[0.0, 0.0, -1.0], [1.0, 0.0, 0.0]]))
            np.testing.assert_allclose(
                got[0], (-math.cos(e) * math.sin(a), math.sin(e), -math.cos(e) * math.cos(a)),
                atol=1e-12, err_msg=f"forward of cell {index}")
            np.testing.assert_allclose(got[1], (math.cos(a), 0.0, -math.sin(a)), atol=1e-12,
                                       err_msg=f"+X of cell {index}")


class EquirectangularMapping(unittest.TestCase):
    def test_forward_is_the_centre_of_the_panorama(self):
        u, v = direction_to_equirect(np.array([[0.0, 0.0, -1.0]]), 512, 256)
        self.assertAlmostEqual(u[0], 256.0, places=9)
        self.assertAlmostEqual(v[0], 128.0, places=9)

    def test_up_is_the_top_edge_and_down_is_the_bottom(self):
        u, v = direction_to_equirect(np.array([[0.0, 1.0, 0.0], [0.0, -1.0, 0.0]]), 512, 256)
        self.assertAlmostEqual(v[0], 0.0, places=9)
        self.assertAlmostEqual(v[1], 256.0, places=9)

    def test_a_quarter_turn_is_a_quarter_of_the_width(self):
        # +X is a quarter turn from forward, about +Y.
        u, _ = direction_to_equirect(np.array([[1.0, 0.0, 0.0]]), 512, 256)
        self.assertAlmostEqual(u[0], 384.0, places=9)

    def test_a_direction_off_every_axis_lands_where_the_arithmetic_puts_it(self):
        """The twin of `Equirect.APixelOffEveryAxisIsWhereTheArithmeticPutsIt` in the core.

        Both suites assert these decimals, worked by hand from longitude 112.5 and latitude 22.5,
        the centre of pixel (6, 1) of an 8 x 4 panorama.
        """
        u, v = direction_to_equirect(np.array([[0.8535533906, 0.3826834324, 0.3535533906]]), 8, 4)
        self.assertAlmostEqual(u[0], 6.5, places=8)
        self.assertAlmostEqual(v[0], 1.5, places=8)

    def test_the_seam_wraps_rather_than_clamping(self):
        just_before = direction_to_equirect(np.array([[-1e-9, 0.0, 1.0]]), 512, 256)[0][0]
        just_after = direction_to_equirect(np.array([[1e-9, 0.0, 1.0]]), 512, 256)[0][0]
        self.assertLess(just_before, 1e-4)
        self.assertGreater(just_after, 512.0 - 1e-4)

    def test_a_long_vector_names_the_same_pixel_as_its_unit_direction(self):
        up_thirty = np.array([[0.0, math.sin(math.radians(30.0)), -math.cos(math.radians(30.0))]])
        unit_u, unit_v = direction_to_equirect(up_thirty, 512, 256)
        long_u, long_v = direction_to_equirect(up_thirty * 2.0, 512, 256)

        np.testing.assert_allclose(long_u, unit_u, atol=1e-12)
        np.testing.assert_allclose(long_v, unit_v, atol=1e-12)
        self.assertGreater(float(unit_v[0]), 1.0, "the arrangement must not already be at the pole")

    def test_a_zero_vector_names_no_direction(self):
        with self.assertRaises(ValueError):
            direction_to_equirect(np.array([[0.0, 0.0, 0.0]]), 512, 256)
        with self.assertRaises(ValueError):
            direction_to_equirect(np.array([[0.0, float("nan"), -1.0]]), 512, 256)


class SamplingAtTheSeam(unittest.TestCase):
    """Wrapping and clamping differ only in the half-pixel strip at each end of a row.

    A frame rendered through the seam lands there by luck, so the sampler is asked directly.
    """

    def test_the_column_past_the_last_one_is_the_first_one(self):
        panorama = np.zeros((4, 8, 3))
        panorama[:, 0] = [1.0, 0.0, 0.0]     # first column, pure red
        panorama[:, 7] = [0.0, 0.0, 1.0]     # last column, pure blue

        sampled = sample_equirect(panorama, np.array([8.0]), np.array([2.0]))

        np.testing.assert_allclose(sampled[0], [0.5, 0.0, 0.5], atol=1e-12)

    def test_the_column_before_the_first_one_is_the_last_one(self):
        panorama = np.zeros((1, 4, 3), dtype=float)
        panorama[0, 0] = [1.0, 0.0, 0.0]
        panorama[0, 3] = [0.0, 0.0, 1.0]
        # A quarter of a pixel left of the first pixel's centre, so the left neighbour is column -1.
        sampled = sample_equirect(panorama, np.array([0.25]), np.array([0.5]))
        np.testing.assert_allclose(sampled[0], [0.75, 0.0, 0.25], atol=1e-12)

    def test_sampling_just_inside_each_edge_returns_that_edge(self):
        panorama = np.zeros((4, 8, 3))
        panorama[:, 0] = [1.0, 0.0, 0.0]
        panorama[:, 7] = [0.0, 0.0, 1.0]

        first = sample_equirect(panorama, np.array([0.5]), np.array([2.0]))
        last = sample_equirect(panorama, np.array([7.5]), np.array([2.0]))

        np.testing.assert_allclose(first[0], [1.0, 0.0, 0.0], atol=1e-12)
        np.testing.assert_allclose(last[0], [0.0, 0.0, 1.0], atol=1e-12)

    def test_a_row_past_the_pole_holds_the_edge_where_a_column_past_the_seam_wraps(self):
        panorama = np.zeros((4, 8, 3))
        panorama[0, :] = [0.0, 1.0, 0.0]
        panorama[3, :] = [1.0, 1.0, 0.0]

        above = sample_equirect(panorama, np.array([4.0]), np.array([-3.0]))
        below = sample_equirect(panorama, np.array([4.0]), np.array([9.0]))

        np.testing.assert_allclose(above[0], [0.0, 1.0, 0.0], atol=1e-12)
        np.testing.assert_allclose(below[0], [1.0, 1.0, 0.0], atol=1e-12)


class ALensThatFoldsIsRefused(unittest.TestCase):
    """Past the fold a pixel has a second preimage, and the solver can land on it.

    It really does project back to the pixel asked about, so a round trip cannot tell (ADR 0046).
    What can is an answer built from the forward map alone, which is what `_near_branch` is.
    """

    @staticmethod
    def _near_branch(lens, pixels, samples=400_000, r_max=8.0):
        """(directions, exists) for each pixel, by tabulating `r * radial(r^2)` up to the fold.

        A function of `r` alone, so only for a lens with no tangential distortion.
        """
        xd = (pixels[:, 0] - lens.cx) / lens.fx
        yd = (pixels[:, 1] - lens.cy) / lens.fy
        rd = np.hypot(xd, yd)

        r = np.linspace(0.0, r_max, samples)
        r2 = r * r
        radial = 1.0 + r2 * (lens.k1 + r2 * (lens.k2 + r2 * lens.k3))
        slope = 1.0 + r2 * (3.0 * lens.k1 + r2 * (5.0 * lens.k2 + r2 * 7.0 * lens.k3))
        folded = np.nonzero((slope <= 0.0) | (radial <= 0.0))[0]
        end = folded[0] if len(folded) else len(r)
        r, f = r[:end], (r * radial)[:end]

        exists = rd <= f.max()
        solved = np.interp(rd, f, r)                    # f increases on this branch
        scale = np.where(rd > 0.0, solved / np.where(rd > 0.0, rd, 1.0), 1.0)
        directions = np.stack([xd * scale, -yd * scale, -np.ones_like(xd)], axis=-1)
        return directions / np.linalg.norm(directions, axis=-1, keepdims=True), exists

    def test_a_folding_lens_answers_no_pixel_from_the_far_side(self):
        # k1 = -1, k2 = 0.3 folds between r = 0.650 and r = 1.256, and the frame corner's two
        # preimages are 24.7 degrees apart.
        lens = bent(lens_from_fov(66.0, 50.0, 48, 36), k1=-1.0, k2=0.3)
        truth, exists = self._near_branch(lens, pixel_centres(lens))
        self.assertTrue(exists.any(), "the arrangement must have answerable pixels")
        self.assertFalse(exists.all(), "and unanswerable ones, or it proves nothing about the fold")

        directions, valid = unproject(lens, pixel_centres(lens))

        self.assertFalse(bool((valid & ~exists).any()),
                         f"{int((valid & ~exists).sum())} pixels answered that have no preimage "
                         "before the fold")
        agreed = valid & exists
        self.assertGreater(int(agreed.sum()), 0, "it refused everything, which proves nothing")
        self.assertLess(worst_angle_deg(directions[agreed], truth[agreed]), 0.01)

    def test_the_lenses_a_phone_has_are_answered_everywhere_and_correctly(self):
        """The other half: the guard must not buy its correctness by refusing everything."""
        base = lens_from_fov(66.0, 50.0, 48, 36)
        for name, coefficients in (
            ("no distortion", {}),
            ("typical phone", {"k1": -0.28, "k2": 0.09}),
            ("strong barrel", {"k1": -0.5, "k2": 0.25}),
            ("pincushion", {"k1": 0.3, "k2": 0.1}),
        ):
            lens = bent(base, **coefficients)
            truth, exists = self._near_branch(lens, pixel_centres(lens))
            self.assertTrue(exists.all(), f"{name}: the arrangement is meant to be answerable")
            directions, valid = unproject(lens, pixel_centres(lens))
            self.assertTrue(valid.all(), f"{name}: a lens that does not fold refused a pixel")
            self.assertLess(worst_angle_deg(directions, truth), 0.01, name)

        # Outside the oracle's reach, so only that it is answered.
        tangential = bent(base, k1=-0.2, p1=0.002, p2=-0.003)
        self.assertTrue(unproject(tangential, pixel_centres(tangential))[1].all())

    def test_a_frame_with_a_rayless_pixel_is_refused_rather_than_rendered_with_holes(self):
        panorama = direction_encoded_panorama(512, 256)
        lens = bent(lens_from_fov(66.0, 50.0, 96, 72), k1=-0.9, k2=0.6, k3=-0.4)
        with self.assertRaises(ValueError):
            render_frame(panorama, lens, Pose.identity())
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaises(ValueError):
                write_dataset(Path(directory), panorama, lens, [Pose.identity()])

    def test_a_fold_in_the_middle_of_the_interval_is_caught(self):
        # The slope is a cubic in r^2, so it can dip below zero partway out and come back by the
        # endpoint. The arrangement is asserted: the endpoint has to look healthy.
        lens = bent(phone_lens(), k1=-9.847065, k2=39.478991, k3=44.682183)
        far = np.array([0.20])
        slope_at_far = 1.0 + far * (3.0 * lens.k1 + far * (5.0 * lens.k2 + far * 7.0 * lens.k3))
        self.assertGreater(float(slope_at_far[0]), 0.0)
        self.assertFalse(bool(radial_map_increases_up_to(lens, far).all()),
                         "an interior fold was certified as sound")

    def test_a_tangential_fold_is_caught_only_by_sampling_along_the_ray(self):
        # Not a lens a phone has. Its fold lies between the optical centre and points that are
        # sound by both the radial closed form and the Jacobian at the point itself.
        lens = bent(lens_from_fov(66.0, 50.0, 64, 48), k1=-0.1, p1=1.2, p2=1.2)
        gx, gy = np.meshgrid(np.linspace(-0.7, 0.7, 21), np.linspace(-0.55, 0.55, 21), indexing="ij")
        xn, yn = gx.ravel(), gy.ravel()
        only_the_ray = (radial_map_increases_up_to(lens, xn * xn + yn * yn)
                        & defined_at(lens, xn, yn) & ~inverts_along_the_ray(lens, xn, yn))
        self.assertGreater(int(only_the_ray.sum()), 0)


class Rendering(unittest.TestCase):
    def _worst_error(self, pose):
        panorama = direction_encoded_panorama(2048, 1024)
        lens = lens_from_fov(66.0, 50.0, 64, 48)
        frame = render_frame(panorama, lens, pose)
        camera_directions, valid = unproject(lens, pixel_centres(lens))
        self.assertTrue(valid.all())
        return worst_angle_deg(frame.reshape(-1, 3), pose.rotate(camera_directions))

    def test_every_rendered_pixel_lands_where_its_own_ray_points(self):
        # In degrees, where the interpolation error at this panorama size is 2.5e-05 of one. A
        # tolerance in colour components says nothing about how far out it lets a render be.
        self.assertLess(self._worst_error(Pose.from_axis_angle((0.0, 1.0, 0.0), math.radians(37.0))),
                        0.001)

    def test_a_frame_straddling_the_seam_renders_as_correctly_as_any_other(self):
        self.assertLess(self._worst_error(Pose.from_axis_angle((0.0, 1.0, 0.0), math.pi)), 0.001)

    def test_a_frame_looking_forward_has_the_panoramas_centre_at_its_principal_point(self):
        panorama = direction_encoded_panorama(1024, 512)
        lens = lens_from_fov(60.0, 45.0, 65, 49)   # odd, so a pixel centre sits on the axis
        frame = render_frame(panorama, lens, Pose.identity())

        centre = frame[lens.height // 2, lens.width // 2]
        self.assertLess(worst_angle_deg(centre[None, :], np.array([[0.0, 0.0, -1.0]])), 0.001)

    def test_turning_the_camera_moves_the_scene_the_other_way(self):
        panorama = direction_encoded_panorama(1024, 512)
        lens = lens_from_fov(60.0, 45.0, 65, 49)
        turned = render_frame(panorama, lens,
                              Pose.from_axis_angle((0.0, 1.0, 0.0), math.radians(20.0)))

        centre = turned[lens.height // 2, lens.width // 2]
        expected = np.array([[-math.sin(math.radians(20.0)), 0.0, -math.cos(math.radians(20.0))]])
        self.assertLess(worst_angle_deg(centre[None, :], expected), 0.001)

    def test_a_colour_that_is_not_a_number_is_refused_rather_than_written_as_black(self):
        # The cast to a byte turns NaN into 0, and black is a colour the scene has.
        for broken in (math.nan, math.inf):
            with self.assertRaises(ValueError):
                _to_bytes(np.array([[[broken, 0.5, 1.0]]]))
        np.testing.assert_array_equal(_to_bytes(np.array([[[-1.0, 0.0, 1.0]]])),
                                      np.array([[[0, 128, 255]]], dtype=np.uint8))


class GroundTruth(unittest.TestCase):
    def test_each_frame_is_the_one_rendered_at_the_rotation_beside_it(self):
        panorama = direction_encoded_panorama(256, 128)
        lens = lens_from_fov(66.0, 50.0, 32, 24)
        poses = [Pose.from_axis_angle((0.0, 1.0, 0.0), math.radians(a)) for a in (0.0, 40.0, 80.0)]

        with tempfile.TemporaryDirectory() as directory:
            self.assertEqual(len(write_dataset(Path(directory), panorama, lens, poses)), 3)
            truth = json.loads((Path(directory) / "truth.json").read_text())
            self.assertEqual(len(truth["frames"]), 3)
            bodies = []
            for entry, pose in zip(truth["frames"], poses):
                for component in "wxyz":
                    self.assertAlmostEqual(entry["rotation"][component], getattr(pose, component),
                                           places=12)
                bodies.append((Path(directory) / entry["file"]).read_bytes().split(b"255\n", 1)[1])
                self.assertEqual(bodies[-1], _to_bytes(render_frame(panorama, lens, pose)).tobytes(),
                                 entry["file"])
        self.assertEqual(len(set(bodies)), 3, "distinct poses produced identical frames")
        self.assertAlmostEqual(truth["intrinsics"]["fx"], lens.fx, places=12)
        self.assertEqual(truth["intrinsics"]["width"], lens.width)

    def test_the_recorded_quaternion_is_the_unit_one_the_frame_was_rendered_with(self):
        unit = Pose.from_axis_angle((0.3, 0.5, -0.8), 0.7)
        long_by_one_percent = Pose(unit.w * 1.01, unit.x * 1.01, unit.y * 1.01, unit.z * 1.01)
        with tempfile.TemporaryDirectory() as directory:
            write_dataset(Path(directory), direction_encoded_panorama(256, 128),
                          lens_from_fov(66.0, 50.0, 32, 24), [long_by_one_percent])
            truth = json.loads((Path(directory) / "truth.json").read_text())
        for component in "wxyz":
            self.assertAlmostEqual(truth["frames"][0]["rotation"][component],
                                   getattr(unit, component), places=12)

    def test_a_rotation_that_is_not_a_rotation_is_refused_rather_than_recorded(self):
        # Four zeros render as the identity and would be written down as four zeros.
        for pose in (Pose(0.0, 0.0, 0.0, 0.0), Pose(math.nan, 0.0, 0.0, 0.0),
                     Pose(math.inf, 0.0, 0.0, 0.0)):
            with tempfile.TemporaryDirectory() as directory:
                out = Path(directory) / "ds"
                with self.assertRaises(ValueError, msg=str(pose)):
                    write_dataset(out, direction_encoded_panorama(128, 64),
                                  lens_from_fov(66.0, 50.0, 16, 12), [Pose.identity(), pose])
                self.assertFalse(out.exists(), "a refused run left frames with no truth beside them")

    def test_a_shorter_second_run_does_not_leave_the_first_ones_frames(self):
        panorama = direction_encoded_panorama(128, 64)
        lens = lens_from_fov(66.0, 50.0, 16, 12)
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / "ds"
            write_dataset(out, panorama, lens, [Pose.identity()] * 5)
            write_dataset(out, panorama, lens, [Pose.identity()] * 2)
            self.assertEqual(len(list(out.glob("frame_*.ppm"))), 2)
            self.assertEqual(len(json.loads((out / "truth.json").read_text())["frames"]), 2)

    def test_a_run_that_fails_part_way_leaves_the_dataset_that_was_there(self):
        panorama = direction_encoded_panorama(128, 64)
        lens = lens_from_fov(66.0, 50.0, 16, 12)
        honest = synth_dataset.render_frame
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / "ds"
            write_dataset(out, panorama, lens, [Pose.identity()] * 2)
            before = {child.name: child.read_bytes() for child in out.iterdir()}

            calls = iter([honest, None])

            def fails_on_the_second(*args, **kwargs):
                render = next(calls)
                if render is None:
                    raise ValueError("this frame could not be rendered")
                return render(*args, **kwargs)

            synth_dataset.render_frame = fails_on_the_second
            try:
                with self.assertRaises(ValueError):
                    write_dataset(out, panorama, lens,
                                  [Pose.from_azimuth_elevation(90.0, 0.0)] * 3)
            finally:
                synth_dataset.render_frame = honest

            self.assertEqual({child.name: child.read_bytes() for child in out.iterdir()}, before)
            self.assertEqual([c.name for c in Path(directory).iterdir()], ["ds"],
                             "a staging directory was left behind")


class AReferenceIsThePanoramaAtThePreviewsPixelCentres(unittest.TestCase):
    """`reference.ppm`: what a preview of the dataset should look like.

    Sampled here, from the world the frames were rendered from, because a reference computed through
    the compositor would agree with it about everything the two get wrong together (ADR 0050).
    """

    def _written(self, panorama, width):
        with tempfile.TemporaryDirectory() as directory:
            write_dataset(Path(directory), panorama, lens_from_fov(66.0, 50.0, 8, 6),
                          [Pose.identity()], reference_width=width)
            raw = (Path(directory) / "reference.ppm").read_bytes()
        header, _, body = raw.partition(b"255\n")
        return header, np.frombuffer(body, dtype=np.uint8)

    def test_at_the_panoramas_own_width_it_is_the_panorama(self):
        # The preview's pixel centres are the panorama's, so each sample is that pixel exactly.
        panorama = direction_encoded_panorama(16, 8)
        header, body = self._written(panorama, 16)
        self.assertEqual(header, b"P6\n16 8\n")
        np.testing.assert_array_equal(body.reshape(8, 16, 3), _to_bytes(panorama))

    def test_at_half_the_width_each_pixel_is_the_two_by_two_block_it_covers(self):
        # A half-width centre is the corner four panorama pixels share: the box average.
        panorama = direction_encoded_panorama(16, 8)
        header, body = self._written(panorama, 8)
        self.assertEqual(header, b"P6\n8 4\n")
        blocks = panorama.reshape(4, 2, 8, 2, 3).mean(axis=(1, 3))
        np.testing.assert_array_equal(body.reshape(4, 8, 3), _to_bytes(blocks))

    def test_a_width_that_is_not_a_previews_is_refused(self):
        # A preview is twice as wide as it is high, so it has no odd width.
        for width in (0, 1, 7, -2):
            with self.subTest(width=width), self.assertRaisesRegex(ValueError, "no preview"):
                self._written(direction_encoded_panorama(16, 8), width)


class TheContractTheCppLoaderReads(unittest.TestCase):
    """The on-disk shape `core/test/support/synthetic_dataset.cpp` parses, pinned from the writer.

    Structural rather than numeric, so that a change fails here, naming the consumer.
    """

    def test_the_header_is_the_three_tokens_the_loader_expects(self):
        panorama = direction_encoded_panorama(64, 32)
        lens = lens_from_fov(66.0, 50.0, 12, 8)
        with tempfile.TemporaryDirectory() as directory:
            write_dataset(Path(directory), panorama, lens, [Pose.identity()])
            raw = (Path(directory) / "frame_0000.ppm").read_bytes()

        self.assertEqual(raw[:3], b"P6\n")
        header, _, body = raw.partition(b"255\n")
        self.assertEqual(header, b"P6\n12 8\n", "the loader parses three whitespace-separated tokens")
        self.assertEqual(len(body), 12 * 8 * 3, "no trailing byte; the loader refuses a longer file")

    def test_truth_json_carries_the_keys_the_loader_reads(self):
        with tempfile.TemporaryDirectory() as directory:
            write_dataset(Path(directory), direction_encoded_panorama(64, 32),
                          lens_from_fov(66.0, 50.0, 12, 8),
                          [Pose.identity(), Pose.from_azimuth_elevation(90.0, 0.0)])
            truth = json.loads((Path(directory) / "truth.json").read_text())

        # The exact key sets, not merely presence: the loader reads a fixed list, so a field added
        # to `Intrinsics` would reach the file and be dropped there without a word.
        self.assertEqual(set(truth), {"intrinsics", "frames", "convention"})
        self.assertEqual(set(truth["intrinsics"]),
                         {"fx", "fy", "cx", "cy", "k1", "k2", "k3", "p1", "p2", "width", "height"})
        for entry in truth["frames"]:
            self.assertEqual(set(entry), {"file", "rotation"})
            self.assertEqual(set(entry["rotation"]), {"w", "x", "y", "z"})
        # The loader refuses a dataset that does not spell this exactly, because a rotation in
        # another convention still loads, still scores, and makes every number wrong.
        self.assertEqual(truth["convention"]["rotation"],
                         "device -> world, unit quaternion, matching sphanorama::Quat")
        self.assertIn("value = b / 255 * 2 - 1", truth["convention"]["pixel_encoding"])

    def test_the_committed_fixture_is_still_this_generator_s_output(self):
        """ADR 0053 commits the fixture so the loader reads what *this* writer produces.

        When this fails, regenerate the fixture; do not edit the expectation.
        """
        fixture = Path(__file__).resolve().parents[1] / "core" / "test" / "data" / "synthetic-ring-4"
        with tempfile.TemporaryDirectory() as directory:
            fresh = Path(directory) / "synthetic-ring-4"
            write_dataset(fresh, _checkerboard_panorama(2048, 1024),
                          lens_from_fov(66.0, 50.0, 48, 36), _ring_of_poses(4))
            for produced in sorted(fresh.iterdir()):
                self.assertEqual(produced.read_bytes(), (fixture / produced.name).read_bytes(),
                                 f"{produced.name} is not what this generator writes")
            self.assertEqual(sorted(p.name for p in fresh.glob("*.ppm")),
                             sorted(p.name for p in fixture.glob("*.ppm")))

    def test_a_three_quarter_turn_is_written_with_the_sign_it_has(self):
        # The loader records the quaternion as spelled, negative scalar part included, and this is
        # what makes one reachable.
        with tempfile.TemporaryDirectory() as directory:
            write_dataset(Path(directory), direction_encoded_panorama(64, 32),
                          lens_from_fov(66.0, 50.0, 12, 8), [Pose.from_azimuth_elevation(270.0, 0.0)])
            truth = json.loads((Path(directory) / "truth.json").read_text())
        self.assertLess(truth["frames"][0]["rotation"]["w"], 0.0)


class TheCommandLineRendersTheLensItIsGiven(unittest.TestCase):
    """From a flag to a byte in a `.ppm`, which the tests of the arithmetic do not walk.

    A coefficient that reached `truth.json` and not the pixels would leave a dataset that says it is
    distorted and is not. The figures quoted are the generated checkerboard's, at 64x48.
    """

    # Magnitudes that render on both signs: `--k3 -0.25` folds inside this frame and is refused.
    COEFFICIENTS = {"k1": 0.15, "k2": 0.08, "k3": 0.12, "p1": 0.01, "p2": 0.01}

    def render(self, directory, name, *extra):
        out = Path(directory) / name
        run_the_tool("--out", str(out), "--frames", "2", "--width", "64", "--height", "48", *extra)
        return out

    def frame(self, directory, name, *extra):
        """The first rendered frame as floats, so two renders can be subtracted."""
        raw = (self.render(directory, name, *extra) / "frame_0000.ppm").read_bytes()
        self.assertTrue(raw.startswith(b"P6\n64 48\n255\n"))
        return np.frombuffer(raw[-64 * 48 * 3:], dtype=np.uint8).reshape(48, 64, 3).astype(float)

    @staticmethod
    def edge_over_centre(a, b):
        """How much more two frames differ outside a centred half-extent box than inside it."""
        difference = np.abs(a - b).mean(axis=2)
        middle = np.zeros_like(difference, dtype=bool)
        middle[12:36, 16:48] = True
        return difference[~middle].mean() / difference[middle].mean()

    @staticmethod
    def tall_over_wide(a, b):
        """The same, split by axis: above and below the box, over left and right of it."""
        difference = np.abs(a - b).mean(axis=2)
        tall = np.concatenate([difference[:12].ravel(), difference[36:].ravel()]).mean()
        wide = np.concatenate([difference[12:36, :16].ravel(), difference[12:36, 48:].ravel()]).mean()
        return tall / wide

    def test_the_coefficients_reach_the_lens_the_dataset_records(self):
        with tempfile.TemporaryDirectory() as directory:
            out = self.render(directory, "ring", "--k1", "-0.12", "--k2", "0.03",
                              "--k3", "-0.001", "--p1", "0.0004", "--p2", "-0.0002")
            lens = json.loads((out / "truth.json").read_text())["intrinsics"]
        self.assertEqual(
            {key: lens[key] for key in ("k1", "k2", "k3", "p1", "p2")},
            {"k1": -0.12, "k2": 0.03, "k3": -0.001, "p1": 0.0004, "p2": -0.0002})

    def test_a_dataset_with_no_coefficients_is_a_pinholes(self):
        # The published accuracy table is measured through one.
        with tempfile.TemporaryDirectory() as directory:
            out = self.render(directory, "ring")
            lens = json.loads((out / "truth.json").read_text())["intrinsics"]
        self.assertEqual([lens[key] for key in ("k1", "k2", "k3", "p1", "p2")], [0.0] * 5)

    def test_every_coefficient_reaches_a_pixel_and_none_stands_in_for_another(self):
        with tempfile.TemporaryDirectory() as directory:
            straight = self.frame(directory, "pinhole")
            each = {name: self.frame(directory, name, f"--{name}", str(value))
                    for name, value in self.COEFFICIENTS.items()}

        # Bytes; the tightest of these is 2.37.
        for name, rendered in each.items():
            self.assertGreater(np.abs(rendered - straight).mean(), 1.0,
                               f"{name} never reached a pixel")
        for one, other in itertools.combinations(sorted(each), 2):
            self.assertGreater(np.abs(each[one] - each[other]).mean(), 1.0,
                               f"{one} and {other} render identically")

        # A swap relabels two renders and moves none of the distances above, so what tells each
        # pair apart is where it acts. k3 is the r^6 term and k2 the r^4, so k3 is the more
        # edge-weighted (236 against 69); p1 displaces mostly along y and p2 along x (2.09 and 0.78).
        self.assertGreater(self.edge_over_centre(straight, each["k3"]),
                           2.0 * self.edge_over_centre(straight, each["k2"]),
                           "k2 and k3 are routed into each other")
        self.assertGreater(self.tall_over_wide(straight, each["p1"]),
                           self.tall_over_wide(straight, each["p2"]),
                           "p1 and p2 are routed into each other")

    def test_a_coefficient_whose_sign_is_dropped_is_caught(self):
        # Turning a barrel into a pincushion moves the pixels further than removing the distortion.
        with tempfile.TemporaryDirectory() as directory:
            straight = self.frame(directory, "pinhole")
            for name, value in self.COEFFICIENTS.items():
                positive = self.frame(directory, f"{name}+", f"--{name}", str(value))
                negative = self.frame(directory, f"{name}-", f"--{name}", str(-value))
                self.assertGreater(
                    np.abs(positive - negative).mean(), np.abs(positive - straight).mean(),
                    f"flipping the sign of {name} changed the render by less than removing it")

    def test_the_sign_of_k1_decides_whether_the_lens_sees_wider_or_narrower(self):
        # The one case that sees the sign convention itself flipped, because it compares against
        # renders with no distortion. A barrel (k1 < 0) takes in more of the world than the pinhole
        # and a pincushion less. The two references keep fy / fx. Only k1: for the higher terms
        # which reference is nearer depends on what the panorama holds.
        with tempfile.TemporaryDirectory() as directory:
            narrower = self.frame(directory, "narrow", "--hfov", "60", "--vfov", "45.0345")
            wider = self.frame(directory, "wide", "--hfov", "72", "--vfov", "55.1016")
            barrel = self.frame(directory, "barrel", "--k1", str(-self.COEFFICIENTS["k1"]))
            pincushion = self.frame(directory, "pincushion", "--k1", str(self.COEFFICIENTS["k1"]))

        self.assertLess(np.abs(barrel - wider).mean(), np.abs(barrel - narrower).mean())
        self.assertLess(np.abs(pincushion - narrower).mean(), np.abs(pincushion - wider).mean())

    def test_a_lens_that_folds_inside_its_own_frame_is_refused_before_anything_renders(self):
        with tempfile.TemporaryDirectory() as directory, counting_renders() as rendered, \
                contextlib.redirect_stderr(io.StringIO()) as complaint:
            with self.assertRaises(SystemExit):
                self.render(directory, "folded", "--k1", "-0.9")
        self.assertIn("no ray behind them", complaint.getvalue())
        self.assertEqual(rendered["n"], 0, "it rendered before refusing a lens it cannot use")


class TheCommandLine(unittest.TestCase):
    def refusal(self, *argv):
        with counting_renders() as rendered, contextlib.redirect_stderr(io.StringIO()) as complaint, \
                self.assertRaises(SystemExit, msg=str(argv)):
            run_the_tool(*argv)
        self.assertEqual(rendered["n"], 0, "it rendered before refusing")
        return complaint.getvalue()

    def test_the_panorama_it_is_given_is_the_one_it_renders(self):
        # A flat one, so every byte of the frame is a number only this file can supply.
        with tempfile.TemporaryDirectory() as directory:
            flat = Path(directory) / "flat.png"
            Image.frombytes("RGB", (8, 4), bytes([200]) * (8 * 4 * 3)).save(flat)
            out = Path(directory) / "dataset"
            self.assertEqual(run_the_tool("--out", str(out), "--frames", "1", "--width", "6",
                                          "--height", "4", "--panorama", str(flat)), 0)
            pixels = (out / "frame_0000.ppm").read_bytes().split(b"255\n", 1)[1]
            self.assertEqual(set(pixels), {200})

    def test_a_panorama_it_cannot_use_is_refused_before_a_frame_renders(self):
        with tempfile.TemporaryDirectory() as directory:
            squashed = Path(directory) / "squashed.png"
            Image.frombytes("RGB", (8, 6), bytes(8 * 6 * 3)).save(squashed)
            out = Path(directory) / "dataset"
            self.assertIn("8x6", self.refusal("--out", str(out), "--panorama", str(squashed)))
            self.refusal("--out", str(out), "--panorama", str(Path(directory) / "absent.png"))
            self.assertFalse(out.exists())

    def test_a_lens_a_count_or_a_size_it_cannot_use_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            out = str(Path(directory) / "ds")
            for flag, value in (("--hfov", "0"), ("--vfov", "-10"), ("--hfov", "180"),
                                ("--width", "0"), ("--height", "-4"), ("--frames", "0"),
                                ("--k1", "nan"), ("--reference-width", "15")):
                self.refusal("--out", out, flag, value)

    def test_an_ordinary_invocation_writes_what_it_says_it_wrote(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / "ds"
            self.assertEqual(run_the_tool("--out", str(out), "--frames", "3", "--width", "32",
                                          "--height", "24", "--reference-width", "16"), 0)
            self.assertEqual(len(list(out.glob("frame_*.ppm"))), 3)
            self.assertEqual(len(json.loads((out / "truth.json").read_text())["frames"]), 3)
            self.assertTrue((out / "reference.ppm").read_bytes().startswith(b"P6\n16 8\n"))


class APanoramaIsReadAsThePixelsItHolds(unittest.TestCase):
    """A panorama read in the wrong colours or the wrong shape still renders and still scores."""

    def test_the_bytes_survive_the_round_trip_to_a_rendered_frames_encoding(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "p.png"
            payload = bytes((7 * index + 13) % 256 for index in range(8 * 4 * 3))
            Image.frombytes("RGB", (8, 4), payload).save(path)
            panorama = read_panorama(path)
            self.assertEqual(panorama.shape, (4, 8, 3))
            self.assertEqual(_to_bytes(panorama).tobytes(), payload)

    def test_a_greyscale_panorama_arrives_with_three_channels(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "p.png"
            Image.frombytes("L", (8, 4), bytes(range(32))).save(path)
            panorama = read_panorama(path)
            self.assertEqual(panorama.shape, (4, 8, 3))
            np.testing.assert_array_equal(panorama[..., 0], panorama[..., 2])

    def test_a_rotation_the_camera_only_wrote_down_is_applied(self):
        # Tagged 6, a 4x8 image is an 8x4 panorama turned clockwise. The pixels are asserted because
        # turning it the other way gives the same shape.
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "p.png"
            image = Image.frombytes("RGB", (4, 8), bytes((5 * i) % 256 for i in range(4 * 8 * 3)))
            exif = image.getexif()
            exif[0x0112] = 6
            image.save(path, exif=exif)
            clockwise = np.rot90(np.asarray(image, dtype=np.float64), k=-1)
            np.testing.assert_array_equal(read_panorama(path), clockwise / 255.0 * 2.0 - 1.0)


if __name__ == "__main__":
    unittest.main()
