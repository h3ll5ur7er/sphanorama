#!/usr/bin/env python3
"""Render the frames a phone would have captured from a panorama, with the truth of where it looked.

Phase 2 measures registration accuracy in degrees against known rotations, and this is what knows
them. It takes an equirectangular panorama and a list of camera orientations, and emits one image
per orientation plus a `truth.json` carrying the rotation and the lens that produced each.

**It implements the lens itself rather than calling the core.** `camera_model` in
`core/src/utilities/` does the same arithmetic, and a dataset rendered through it would cancel any
error the two share: the harness would certify a broken projection as accurate (ADR 0050). This is a
port and not an independent derivation, so what carries the weight is that both are pinned to the
same decimals, worked by hand from the published Brown-Conrady form. See
`test_distortion_terms_are_opencvs_in_opencvs_order` and its twin in the C++ suite.

Conventions, matching `contracts/cpp/sphanorama/types.h` and ADR 0046:

- **Camera space**: -Z forward, +Y up, +X right.
- **Image space**: +x right, +y down, origin at the top-left corner, `cx = width / 2`. That last is
  half a pixel away from OpenCV's `(width - 1) / 2`, and a residual is measured in pixels.
- **World space**: the same axes; a `Pose` is device -> world, as `Quat` is.
- **Equirectangular**: longitude 0 is -Z (forward) and increases toward +X; latitude +90 is +Y and
  sits at row 0. So forward lands at exactly `(width / 2, height / 2)` in the panorama's own
  coordinates, which is a pixel *corner*: an integer here is an edge (see `direction_to_equirect`).

**The lens takes distortion.** `--k1 --k2 --k3 --p1 --p2` are Brown-Conrady in OpenCV's
`k1 k2 p1 p2 k3` convention, defaulting to a pinhole. A lens that stops being invertible inside its
own frame is refused before a frame is spent.

Run it: `uv run --locked --group datasets tools/synth_dataset.py --out datasets/ring`. The
`datasets` group carries numpy and Pillow; the checkers stay standard-library only (ADR 0050,
ADR 0059).
"""
from __future__ import annotations

import argparse
import json
import math
import shutil
from dataclasses import asdict, dataclass
from pathlib import Path

import numpy as np
from PIL import Image, ImageOps

# Newton on the distortion, as the core's solver does it. More passes than the core allows itself,
# since this runs offline on whole images at a time.
INVERSE_ITERATIONS = 30

# The settled-step early exit, which the core calls `kSettledStepNormalised`. Not the bound that
# decides a refusal: that is the next one.
INVERSE_TOLERANCE = 1e-12

# The round-trip acceptance bound, and the same number as the core's `kInverseToleranceNormalised`.
# In normalised units rather than pixels, so the refusal boundary does not move with the focal
# length.
INVERSE_ACCEPTANCE_NORMALISED = 1e-9

# How far a step may be halved, and how far a starting guess may be pulled toward the optical
# centre, before the pixel is given up on.
BACKTRACK_STEPS = 30


@dataclass
class Intrinsics:
    """A pinhole lens with Brown-Conrady distortion, in OpenCV's `k1 k2 p1 p2 k3` convention."""

    fx: float = 0.0
    fy: float = 0.0
    cx: float = 0.0
    cy: float = 0.0
    k1: float = 0.0
    k2: float = 0.0
    k3: float = 0.0
    p1: float = 0.0
    p2: float = 0.0
    width: int = 0
    height: int = 0


@dataclass(frozen=True)
class Pose:
    """A camera orientation, device -> world, as a unit quaternion."""

    w: float = 1.0
    x: float = 0.0
    y: float = 0.0
    z: float = 0.0

    @staticmethod
    def identity() -> "Pose":
        return Pose()

    @staticmethod
    def from_axis_angle(axis: tuple[float, float, float], radians: float) -> "Pose":
        length = math.sqrt(sum(component * component for component in axis))
        if length == 0.0:
            return Pose()
        half = radians * 0.5
        scale = math.sin(half) / length
        return Pose(math.cos(half), axis[0] * scale, axis[1] * scale, axis[2] * scale)

    @staticmethod
    def from_azimuth_elevation(azimuth_deg: float, elevation_deg: float) -> "Pose":
        """Azimuth turns about +Y from the forward axis; elevation lifts toward +Y.

        The same convention `FromAzimuthElevation` uses, so a pose written here names the same
        direction the coverage planner would.
        """
        yaw = Pose.from_axis_angle((0.0, 1.0, 0.0), math.radians(azimuth_deg))
        pitch = Pose.from_axis_angle((1.0, 0.0, 0.0), math.radians(elevation_deg))
        return yaw.then(pitch)

    def then(self, other: "Pose") -> "Pose":
        """This rotation followed by `other` in its own frame — quaternion multiply, self * other."""
        return Pose(
            self.w * other.w - self.x * other.x - self.y * other.y - self.z * other.z,
            self.w * other.x + self.x * other.w + self.y * other.z - self.z * other.y,
            self.w * other.y - self.x * other.z + self.y * other.w + self.z * other.x,
            self.w * other.z + self.x * other.y - self.y * other.x + self.z * other.w,
        )

    def normalised(self) -> "Pose":
        """The unit quaternion naming the same rotation, or a refusal.

        Scaled by the largest component before anything is squared: `sqrt(w*w + x*x + ...)`
        overflows on a component near 1e200 and underflows near 1e-200, and either way a half turn
        would render as the identity. All zeros is not a rotation, and is refused rather than
        written down beside a frame rendered at the identity.
        """
        components = (self.w, self.x, self.y, self.z)
        if not all(math.isfinite(component) for component in components):
            raise ValueError(f"a rotation needs four finite components, not {components}")
        largest = max(abs(component) for component in components)
        if largest == 0.0:
            raise ValueError("an all-zero quaternion names no rotation")
        w, x, y, z = (component / largest for component in components)
        norm = math.sqrt(w * w + x * x + y * y + z * z)
        return Pose(w / norm, x / norm, y / norm, z / norm)

    def rotate(self, vectors: np.ndarray) -> np.ndarray:
        """Rotate an (N, 3) array of vectors from camera space into world space.

        Normalised first, as `sphanorama::Rotate` does: a quaternion 1% off unit turns a direction
        0.69 degrees away from the rotation `truth.json` records.
        """
        unit = self.normalised()
        w, x, y, z = unit.w, unit.x, unit.y, unit.z
        u = np.array([x, y, z], dtype=float)
        cross = np.cross(u, vectors)
        return vectors + 2.0 * w * cross + 2.0 * np.cross(u, cross)


def _every_pixel_centre(lens: Intrinsics) -> np.ndarray:
    """This lens's pixel centres, as an (n, 2) array of camera-model coordinates.

    Shared by the render and the pre-flight fold check so the two ask about the same points. At
    half-integers, because the origin is the top-left corner of the image (`camera_model.h`).
    """
    us, vs = np.meshgrid(np.arange(lens.width) + 0.5, np.arange(lens.height) + 0.5, indexing="xy")
    return np.stack([us.ravel(), vs.ravel()], axis=-1)


def lens_from_fov(horizontal_fov_deg: float, vertical_fov_deg: float, width: int,
                  height: int, *, k1: float = 0.0, k2: float = 0.0, k3: float = 0.0,
                  p1: float = 0.0, p2: float = 0.0) -> Intrinsics:
    """The lens a camera with this field of view would have, with the distortion it is given.

    The coefficients are keyword-only because `p1` and `p2` are adjacent and easy to swap.

    Refuses at 180 degrees and wider, where the half-angle's tangent is infinite and a rectilinear
    lens has stopped existing — the same boundary `LensFromFieldOfView` draws.
    """
    for angle in (horizontal_fov_deg, vertical_fov_deg):
        if not math.isfinite(angle) or angle <= 0.0 or angle >= 180.0:
            raise ValueError(f"field of view {angle} is not one a rectilinear lens can have")
    if width <= 0 or height <= 0:
        raise ValueError("a frame needs a positive width and height")

    half_width = width / 2.0
    half_height = height / 2.0
    return Intrinsics(
        fx=half_width / math.tan(math.radians(horizontal_fov_deg) / 2.0),
        fy=half_height / math.tan(math.radians(vertical_fov_deg) / 2.0),
        cx=half_width,
        cy=half_height,
        width=width,
        height=height,
        k1=k1, k2=k2, k3=k3, p1=p1, p2=p2,
    )


def is_usable_lens(lens: Intrinsics) -> bool:
    """Whether this describes a camera at all — the core's `IsUsableLens`.

    A default `Intrinsics` has `fx = fy = 0`, which maps the entire world onto pixel (0, 0): a
    constant map, which is its own inverse everywhere, so no round trip would notice.
    """
    values = (lens.fx, lens.fy, lens.cx, lens.cy,
              lens.k1, lens.k2, lens.k3, lens.p1, lens.p2)
    if not all(math.isfinite(value) for value in values):
        return False
    if not (lens.fx > 0.0 and lens.fy > 0.0 and lens.width > 0 and lens.height > 0):
        return False
    # Inside the image, as the core requires. Neither the field of view nor the fold reasoning
    # describes a lens whose centre is outside its own frame.
    return (0.0 < lens.cx < float(lens.width)) and (0.0 < lens.cy < float(lens.height))


def _radial(lens: Intrinsics, r2: np.ndarray) -> np.ndarray:
    return 1.0 + r2 * (lens.k1 + r2 * (lens.k2 + r2 * lens.k3))


@dataclass
class Distorted:
    """Where the distortion sends a point, and its Jacobian there, in one evaluation.

    One evaluation so that the fold test and the solver cannot disagree about where the fold is,
    which is the disagreement `camera_model` exists to prevent.
    """
    x: np.ndarray
    y: np.ndarray
    radial: np.ndarray
    dxdx: np.ndarray
    dydy: np.ndarray
    cross: np.ndarray
    determinant: np.ndarray


def distort_at(lens: Intrinsics, xn: np.ndarray, yn: np.ndarray) -> Distorted:
    """The core's `DistortAt`: the distorted point and the Jacobian at it, together."""
    r2 = xn * xn + yn * yn
    radial = _radial(lens, r2)
    x = xn * radial + 2.0 * lens.p1 * xn * yn + lens.p2 * (r2 + 2.0 * xn * xn)
    y = yn * radial + lens.p1 * (r2 + 2.0 * yn * yn) + 2.0 * lens.p2 * xn * yn
    d_radial = lens.k1 + r2 * (2.0 * lens.k2 + r2 * 3.0 * lens.k3)   # d(radial)/d(r2)
    dxdx = radial + 2.0 * xn * xn * d_radial + 2.0 * lens.p1 * yn + 6.0 * lens.p2 * xn
    dydy = radial + 2.0 * yn * yn * d_radial + 6.0 * lens.p1 * yn + 2.0 * lens.p2 * xn
    cross = 2.0 * xn * yn * d_radial + 2.0 * lens.p1 * xn + 2.0 * lens.p2 * yn
    return Distorted(x=x, y=y, radial=radial, dxdx=dxdx, dydy=dydy, cross=cross,
                     determinant=dxdx * dydy - cross * cross)


def defined_at(lens: Intrinsics, xn: np.ndarray, yn: np.ndarray) -> np.ndarray:
    """Whether the forward map is orientation-preserving here — the core's `DefinedAt`.

    Both halves are needed. A radius past the fold has `radial < 0`, which flips the sign of `xd`,
    and the round trip then passes, because that wrong answer really is a preimage (ADR 0046).
    """
    at = distort_at(lens, xn, yn)
    return (at.radial > 0.0) & (at.determinant > 0.0)


def _radial_slope(lens: Intrinsics, u: np.ndarray) -> np.ndarray:
    """d/dr of `r * radial(r^2)`, in `u = r^2` — the core's `RadialSlope`."""
    return 1.0 + u * (3.0 * lens.k1 + u * (5.0 * lens.k2 + u * 7.0 * lens.k3))


def radial_map_increases_up_to(lens: Intrinsics, r2: np.ndarray) -> np.ndarray:
    """Whether `r * radial(r^2)` increases over the *whole* way out to this radius.

    The core's `RadialMapIncreasesUpTo`. The slope is 1 at the optical centre, so the endpoint and
    every interior local minimum settle it; those sit at the roots of `3k1 + 10k2 u + 21k3 u^2`. A
    cubic can dip below zero partway out and return, which is why the endpoint alone is not enough.
    """
    r2 = np.asarray(r2, dtype=float)
    increases = _radial_slope(lens, r2) > 0.0        # NaN refuses, as the core's `!(x > 0.0)` does

    a, b, c = 21.0 * lens.k3, 10.0 * lens.k2, 3.0 * lens.k1
    if a == 0.0:
        if b == 0.0:
            return increases                          # affine or constant: it cannot turn
        turning_points = [-c / b]
    else:
        discriminant = b * b - 4.0 * a * c
        # A NaN discriminant is "I could not tell", not "no real roots": taking the no-roots exit on
        # it would skip both interior checks.
        if not math.isfinite(discriminant):
            return np.zeros_like(increases, dtype=bool)
        if discriminant < 0.0:
            return increases                          # never turns: the endpoint settled it
        root = math.sqrt(discriminant)
        turning_points = [(-b + root) / (2.0 * a), (-b - root) / (2.0 * a)]

    for u in turning_points:
        # A turning point outside (0, r2) says nothing about this interval, and a non-finite one
        # compares false against both bounds, which is the same answer and the right one.
        if math.isfinite(u) and u > 0.0:
            increases &= (r2 <= u) | (_radial_slope(lens, u) > 0.0)
    return increases


RAY_SAMPLES = 64


def inverts_along_the_ray(lens: Intrinsics, xn: np.ndarray, yn: np.ndarray) -> np.ndarray:
    """Whether the distortion inverts everywhere from the optical centre out to this point.

    The core's `DistortionInvertsAlongTheRay`. `defined_at` is not this: a pointwise test says the
    map is fine *here* and nothing about what it did on the way, so a solution that leapt the fold
    and landed somewhere well-behaved on the far side passes it.

    The radial half is exact and closed-form. The tangential half is not, since `p1` and `p2` break
    the reduction to one dimension, so the determinant is sampled along the ray and a fold thinner
    than a sixty-fourth of it slips through. That is the core's limit too.
    """
    inverts = radial_map_increases_up_to(lens, xn * xn + yn * yn)
    if lens.p1 == 0.0 and lens.p2 == 0.0:
        return inverts                                # radial only, and that was exact
    for i in range(1, RAY_SAMPLES + 1):
        t = i / RAY_SAMPLES
        inverts &= defined_at(lens, xn * t, yn * t)
    return inverts


def _distort(lens: Intrinsics, xn: np.ndarray, yn: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Brown-Conrady forward. Through `distort_at`, which *is* `DistortAt`."""
    at = distort_at(lens, xn, yn)
    return at.x, at.y


def project(lens: Intrinsics, camera_space: np.ndarray) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Camera-space directions to pixels. Returns (u, v, valid), one entry per input row."""
    if not is_usable_lens(lens):
        raise ValueError("this is not a lens: fx, fy, width and height must all be positive")

    camera_space = np.asarray(camera_space, dtype=float)
    depth = -camera_space[:, 2]

    # `> 0` rather than `<= 0`, so a NaN refuses rather than passes. Finiteness is separate: an
    # infinite depth is greater than zero and divides to the principal point.
    valid = np.isfinite(depth) & (depth > 0.0)
    valid &= np.isfinite(camera_space).all(axis=-1)
    safe_depth = np.where(valid, depth, 1.0)
    xn = camera_space[:, 0] / safe_depth
    yn = -camera_space[:, 1] / safe_depth      # the world's up is the image's down
    valid &= np.isfinite(xn) & np.isfinite(yn)

    # Refused here past the fold, as the core's `Project` is, because `unproject` adjudicates its
    # own answer by projecting it back. A row already refused is computed on as zero, so that no
    # infinity reaches the cubic and the Jacobian.
    safe_xn = np.where(valid, xn, 0.0)
    safe_yn = np.where(valid, yn, 0.0)
    valid &= inverts_along_the_ray(lens, safe_xn, safe_yn)

    xd, yd = _distort(lens, safe_xn, safe_yn)
    u = lens.fx * xd + lens.cx
    v = lens.fy * yd + lens.cy
    valid &= np.isfinite(u) & np.isfinite(v)

    # Last, after the finiteness test has read the real values. A refused row carries no number that
    # could be mistaken for a pixel: `safe_depth = 1.0` would land it on the principal point.
    return np.where(valid, u, np.nan), np.where(valid, v, np.nan), valid


def unproject(lens: Intrinsics, pixels: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Pixels to unit camera-space directions, by Newton on the distortion.

    Returns (directions, valid). A pixel whose distortion does not invert is refused rather than
    answered with the nearest thing that iterated, which is the rule ADR 0046 sets for the core.
    """
    if not is_usable_lens(lens):
        raise ValueError("this is not a lens: fx, fy, width and height must all be positive")

    pixels = np.asarray(pixels, dtype=float)

    # A non-finite pixel is refused up front, as the core does it. It would come out refused anyway,
    # after dragging the whole batch through invalid arithmetic. Asked of `xd` and `yd`, since a
    # finite pixel can divide to an infinite one.
    xd = (pixels[:, 0] - lens.cx) / lens.fx
    yd = (pixels[:, 1] - lens.cy) / lens.fy
    usable_pixel = np.isfinite(xd) & np.isfinite(yd)
    xd = np.where(usable_pixel, xd, 0.0)
    yd = np.where(usable_pixel, yd, 0.0)

    xn = xd.copy()
    yn = yd.copy()

    # Pull the starting guess in until it is somewhere the map is defined. Without this a pincushion
    # lens starts outside its own answer and the first step leaps the fold — ADR 0046 records the
    # core refusing pixels its own `Project` had just produced for exactly that reason.
    for _ in range(BACKTRACK_STEPS):
        outside = ~defined_at(lens, xn, yn)
        if not outside.any():
            break
        xn = np.where(outside, xn * 0.5, xn)
        yn = np.where(outside, yn * 0.5, yn)

    for _ in range(INVERSE_ITERATIONS):
        at = distort_at(lens, xn, yn)
        fx_ = at.x - xd
        fy_ = at.y - yd
        residual = fx_ * fx_ + fy_ * fy_
        dxdx, dydy, cross, determinant = at.dxdx, at.dydy, at.cross, at.determinant

        usable = determinant > 0.0        # not `abs(...) > eps`: a negative one is the fold
        safe = np.where(usable, determinant, 1.0)
        full_x = np.where(usable, -(dydy * fx_ - cross * fy_) / safe, 0.0)
        full_y = np.where(usable, -(dxdx * fy_ - cross * fx_) / safe, 0.0)

        # Arrived. Tested on the **full** step, before the damping, where the core puts it: when
        # Newton converges exactly the full step is zero, every halving of it leaves the residual
        # where it stands, and the strict test below would reject all thirty in turn.
        if float(np.max(full_x * full_x + full_y * full_y, initial=0.0)) <= (
                INVERSE_TOLERANCE * INVERSE_TOLERANCE):
            break

        # Damped, and the damping is what keeps a step from crossing the fold: halve until the
        # trial point is both defined and strictly closer than where it stands.
        scale = np.ones_like(xn)
        taken = np.zeros_like(xn, dtype=bool)
        step_x = np.zeros_like(xn)
        step_y = np.zeros_like(yn)
        for _ in range(BACKTRACK_STEPS):
            trial_x = np.where(taken, xn + step_x, xn + scale * full_x)
            trial_y = np.where(taken, yn + step_y, yn + scale * full_y)
            trial = distort_at(lens, trial_x, trial_y)
            t_fx = trial.x - xd
            t_fy = trial.y - yd
            better = ((trial.radial > 0.0) & (trial.determinant > 0.0)
                      & ((t_fx * t_fx + t_fy * t_fy) < residual))
            accept = better & ~taken
            step_x = np.where(accept, scale * full_x, step_x)
            step_y = np.where(accept, scale * full_y, step_y)
            taken |= accept
            if taken.all():
                break
            scale = np.where(taken, scale, scale * 0.5)

        xn = xn + step_x
        yn = yn + step_y
        if (np.max(np.abs(step_x), initial=0.0) < INVERSE_TOLERANCE
                and np.max(np.abs(step_y), initial=0.0) < INVERSE_TOLERANCE):
            break

    directions = np.stack([xn, -yn, -np.ones_like(xn)], axis=-1)
    directions /= np.linalg.norm(directions, axis=-1, keepdims=True)

    # The fold test lives in `project`, and this asks `project`, as the core's `Unproject` does. A
    # second copy here would shadow it: either could then be deleted without a test noticing.
    back_u, back_v, back_valid = project(lens, directions)
    # Compared in normalised units, so the bound means the same thing at every frame size.
    landed = ((np.abs(back_u - pixels[:, 0]) / lens.fx < INVERSE_ACCEPTANCE_NORMALISED)
              & (np.abs(back_v - pixels[:, 1]) / lens.fy < INVERSE_ACCEPTANCE_NORMALISED))
    finite = np.isfinite(xn) & np.isfinite(yn) & usable_pixel
    valid = back_valid & landed & finite

    # A refused direction comes back as NaN rather than as a unit vector, which would read as an
    # answer.
    return np.where(valid[:, None], directions, np.nan), valid


def direction_to_equirect(directions: np.ndarray, width: int,
                          height: int) -> tuple[np.ndarray, np.ndarray]:
    """World directions to floating-point panorama coordinates.

    Longitude 0 is -Z and increases toward +X; latitude +90 is +Y at row 0. Returns coordinates in
    pixels, where an integer value is a pixel *edge* — so the centre of pixel (0, 0) is (0.5, 0.5).
    """
    directions = np.asarray(directions, dtype=float)
    norms = np.linalg.norm(directions, axis=-1, keepdims=True)
    if not np.all(np.isfinite(norms) & (norms > 0.0)):
        raise ValueError("a zero or non-finite vector names no direction, so it has no pixel")
    unit = directions / norms

    longitude = np.arctan2(unit[:, 0], -unit[:, 2])
    latitude = np.arcsin(np.clip(unit[:, 1], -1.0, 1.0))
    u = (longitude / (2.0 * math.pi) + 0.5) * width
    v = (0.5 - latitude / math.pi) * height
    return u, v


def sample_equirect(panorama: np.ndarray, u: np.ndarray, v: np.ndarray) -> np.ndarray:
    """Bilinear sample, wrapping in longitude and clamping in latitude.

    Wrapping is not a nicety: a frame straddling the seam is the ordinary case for a sphere, and
    clamping there would draw a smear down the one column every such frame contains.
    """
    height, width = panorama.shape[:2]
    x = u - 0.5
    # Not clamped: the row indices are clipped below, and past either edge both rows are the same
    # one, so the blend weight cannot matter.
    y = v - 0.5

    x0 = np.floor(x).astype(np.int64)
    y0 = np.floor(y).astype(np.int64)
    fx = (x - x0)[:, None]
    fy = (y - y0)[:, None]

    x0m = x0 % width
    x1m = (x0 + 1) % width
    y0c = np.clip(y0, 0, height - 1)
    y1c = np.clip(y0 + 1, 0, height - 1)

    top = panorama[y0c, x0m] * (1.0 - fx) + panorama[y0c, x1m] * fx
    bottom = panorama[y1c, x0m] * (1.0 - fx) + panorama[y1c, x1m] * fx
    return top * (1.0 - fy) + bottom * fy


def unusable_pixels(lens: Intrinsics) -> tuple[np.ndarray, int]:
    """Every pixel centre's direction, and how many of them have no ray behind them.

    One place decides what "this lens folds in its own frame" means, for the two that ask: the
    render, which cannot colour a pixel with no direction, and the command line, which would rather
    refuse before it spends anything.
    """
    directions, valid = unproject(lens, _every_pixel_centre(lens))
    return directions, int((~valid).sum())


def render_frame(panorama: np.ndarray, lens: Intrinsics, pose: Pose) -> np.ndarray:
    """One frame, as a (height, width, channels) float array.

    **A lens with any pixel that has no ray behind it is refused, and the frame is the check.**
    There is no colour that can mean "no ray": black and mid-grey are both colours a scene produces.
    Every pixel of the actual frame is asked, rather than a grid over the lens, because that is
    exact.
    """
    camera_directions, rayless = unusable_pixels(lens)
    # Before the directions are used for anything: `direction_to_equirect` refuses a non-finite one
    # too, with a message that names the vector rather than the lens.
    if rayless:
        raise ValueError(
            f"{rayless} of {lens.width * lens.height} pixels of this frame have no ray behind "
            "them: the lens stops being invertible inside its own frame, and no colour could "
            "honestly stand for a missing direction")

    world = pose.rotate(camera_directions)
    u, v = direction_to_equirect(world, panorama.shape[1], panorama.shape[0])
    colours = sample_equirect(panorama, u, v)
    return colours.reshape(lens.height, lens.width, panorama.shape[2])


def _to_bytes(frame: np.ndarray) -> np.ndarray:
    """Map a signed unit-range frame onto bytes: `b = round((value + 1) / 2 * 255)`."""
    # The cast turns NaN into 0, which is black, a colour the scene produces.
    if not np.isfinite(frame).all():
        raise ValueError(
            f"{int((~np.isfinite(frame)).sum())} colour components are not finite, and every byte "
            "this could encode them as is a colour an ordinary scene produces")
    return np.round(np.clip((frame + 1.0) * 0.5, 0.0, 1.0) * 255.0).astype(np.uint8)


def reference_panorama(panorama: np.ndarray, width: int) -> np.ndarray:
    """The panorama as a `width`-wide preview of the dataset should draw it: sampled at each of that
    preview's pixel centres.

    Only an even width has a preview: a preview is twice as wide as it is high.
    """
    if width < 2 or width % 2:
        raise ValueError(f"a reference {width} wide has no preview to be the reference of: a "
                         "preview is an even width, twice its height")
    height = width // 2
    v, u = np.meshgrid(np.arange(height) + 0.5, np.arange(width) + 0.5, indexing="ij")
    scale_u = panorama.shape[1] / width
    scale_v = panorama.shape[0] / height
    colours = sample_equirect(panorama, u.ravel() * scale_u, v.ravel() * scale_v)
    return colours.reshape(height, width, panorama.shape[2])


def write_dataset(out: Path, panorama: np.ndarray, lens: Intrinsics,
                  poses: list[Pose], reference_width: int | None = None) -> list[Path]:
    """Render every pose and write the frames beside the truth that describes them.

    Binary Netpbm rather than PNG: a P6 file is a header and the pixels, which any consumer can read
    in a dozen lines. Measurement datasets are regenerated rather than committed, so the size is a
    cost nobody carries for long. The one that is committed, `core/test/data/synthetic-ring-4`, is a
    format fixture: the C++ loader is read against bytes this writer produced (ADR 0053).

    `reference_width` also writes `reference.ppm`, `reference_panorama` at that width, which is the
    compositor's round trip's answer key (ADR 0068). `truth.json` does not name it: the header says
    its size, and the one consumer passes the width it asked for.
    """
    if panorama.ndim != 3 or panorama.shape[2] != 3:
        raise ValueError(
            f"a P6 file is three bytes a pixel and this panorama has shape {panorama.shape}; the "
            "header would describe a frame the payload is not")
    # Before anything is staged, so a width with no preview costs nothing.
    reference = None if reference_width is None else reference_panorama(panorama, reference_width)

    # Normalised here, not only in `rotate`, so that the file records the rotation the frame was
    # rendered at.
    poses = [pose.normalised() for pose in poses]

    # Written into a staging directory and moved into place only once every byte is on disk, so that
    # a run that fails leaves the dataset that was there.
    out.parent.mkdir(parents=True, exist_ok=True)
    staging = out.parent / f".{out.name}.partial"
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir(parents=True)

    # Rendered one at a time: 480 frames at 640x480 held at once is 406 MB, and `--frames` has no
    # ceiling.
    frames = []
    try:
        for index, pose in enumerate(poses):
            frame = _to_bytes(render_frame(panorama, lens, pose))
            name = f"frame_{index:04d}.ppm"
            with (staging / name).open("wb") as handle:
                handle.write(b"P6\n%d %d\n255\n" % (lens.width, lens.height))
                handle.write(frame.tobytes())
            frames.append({
                "file": name,
                "rotation": {"w": pose.w, "x": pose.x, "y": pose.y, "z": pose.z},
            })

        truth = {
            # For a consumer reading these frames in another language. The C++ loader checks
            # `rotation` and reads nothing else of it.
            "convention": {
                "camera_space": "-Z forward, +Y up, +X right",
                "image_space": "+x right, +y down, origin at the top-left corner",
                "principal_point": "this generator's lenses are built with cx = width / 2, half a pixel "
                                   "from OpenCV's (width - 1) / 2; read the value from intrinsics rather "
                                   "than assuming it",
                "equirectangular": "longitude 0 is -Z and increases toward +X; latitude +90 is +Y at "
                                   "row 0; an integer coordinate is a pixel edge, so forward lands on "
                                   "the corner at (width / 2, height / 2)",
                "rotation": "device -> world, unit quaternion, matching sphanorama::Quat",
                "pixel_encoding": "each byte b is a signed component: value = b / 255 * 2 - 1, so 0 is "
                                  "-1.0, 128 is +0.00392 and 255 is +1.0; there is no gamma and no "
                                  "colour space. A consumer that assumes unsigned [0, 1] reads every "
                                  "frame with its contrast halved and its zero in the wrong place",
            },
            "intrinsics": asdict(lens),
            "frames": frames,
        }
        (staging / "truth.json").write_text(json.dumps(truth, indent=2) + "\n")
        if reference is not None:
            with (staging / "reference.ppm").open("wb") as handle:
                handle.write(b"P6\n%d %d\n255\n" % (reference.shape[1], reference.shape[0]))
                handle.write(_to_bytes(reference).tobytes())
    except BaseException:
        shutil.rmtree(staging, ignore_errors=True)
        raise

    # The swap is two directory renames rather than a file-by-file move, so a failure at any step
    # leaves one dataset or the other complete and never a mixture.
    displaced = out.parent / f".{out.name}.replaced"
    shutil.rmtree(displaced, ignore_errors=True)
    try:
        if out.exists():
            out.replace(displaced)
        staging.replace(out)
    except BaseException:
        # Put back whatever was there and leave nothing else behind.
        if displaced.exists() and not out.exists():
            displaced.replace(out)
        shutil.rmtree(staging, ignore_errors=True)
        raise
    shutil.rmtree(displaced, ignore_errors=True)
    return [out / f"frame_{index:04d}.ppm" for index in range(len(frames))]


def read_panorama(path: Path) -> np.ndarray:
    """An equirectangular photograph, in the signed unit range the renderer samples.

    [-1, 1] rather than [0, 1] because that is what `_to_bytes` encodes: a byte read here and the
    byte written for a pixel that samples it are the same number.

    A panorama that is not 2:1 is not one. Longitude spans the width and latitude the height
    whatever the ratio, so the world would come out squashed in elevation while every rotation in
    `truth.json` stays exactly right. The orientation tag is applied before that ratio is judged,
    because a phone writes the tag rather than turning the pixels, and a sideways panorama is 1:2.
    """
    try:
        with Image.open(path) as opened:
            upright = ImageOps.exif_transpose(opened)
            pixels = np.asarray(upright.convert("RGB"), dtype=np.float64)
    # Its own arm, because "could not be read as an image" sends a reader looking for corruption in
    # a file that is merely large, and because it is not an `OSError`.
    except Image.DecompressionBombError as failure:
        raise ValueError(
            f"{path} holds more pixels than Pillow will decode: {failure}. A 2:1 panorama crosses "
            f"that limit at about 18,900 pixels wide, so downscale it, or raise "
            f"Image.MAX_IMAGE_PIXELS if you know where the file came from") from failure
    except OSError as failure:
        raise ValueError(f"{path} could not be read as an image: {failure}") from failure

    height, width = pixels.shape[:2]
    if width != 2 * height:
        raise ValueError(
            f"{path} is {width}x{height}, and an equirectangular panorama covers 360 degrees of "
            f"longitude by 180 of latitude, so it is twice as wide as it is tall")
    return pixels / 255.0 * 2.0 - 1.0


def _checkerboard_panorama(width: int, height: int, squares: int = 64) -> np.ndarray:
    """Texture with no photograph behind it, for a render that is not measuring accuracy.

    The default because the tests that pin this file's arithmetic want a panorama they can compute.
    A measurement wants `--panorama`: a checkerboard is periodic, so a wrong match looks exactly
    like a right one.
    """
    v, u = np.meshgrid(np.arange(height), np.arange(width), indexing="ij")
    cell = ((u * squares // width) + (v * squares // height)) % 2
    noise = np.sin(u * 0.11) * np.cos(v * 0.07)
    value = cell * 0.6 + noise * 0.4
    return np.stack([value, value * 0.8, value * 0.6], axis=-1)


def _ring_of_poses(count: int, elevation_deg: float = 0.0) -> list[Pose]:
    return [Pose.from_azimuth_elevation(360.0 * i / count, elevation_deg) for i in range(count)]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", type=Path, required=True, help="directory to write the dataset to")
    parser.add_argument("--frames", type=int, default=12, help="how many frames in the ring")
    parser.add_argument("--width", type=int, default=640)
    parser.add_argument("--height", type=int, default=480)
    parser.add_argument("--hfov", type=float, default=66.0)
    parser.add_argument("--vfov", type=float, default=50.0)
    # A pinhole by default: the committed fixture and the accuracy dataset are both one, and a
    # default that acquired a coefficient would silently move a published figure.
    for coefficient in ("k1", "k2", "k3", "p1", "p2"):
        parser.add_argument(f"--{coefficient}", type=float, default=0.0,
                            help=f"Brown-Conrady {coefficient} (default 0, a pinhole)")
    parser.add_argument("--panorama", type=Path,
                        help="an equirectangular image to render from; without it, a checkerboard")
    parser.add_argument("--reference-width", type=int,
                        help="also write reference.ppm: the panorama as a preview this wide "
                             "should draw it (even, at least 2)")
    args = parser.parse_args()

    # Checked before anything is rendered, because rendering is the expensive part.
    if args.frames < 1:
        parser.error(f"--frames must be at least 1, not {args.frames}")
    for name, value in (("--width", args.width), ("--height", args.height)):
        if value < 1:
            parser.error(f"{name} must be at least 1, not {value}")
    for name, value in (("--hfov", args.hfov), ("--vfov", args.vfov)):
        if not 0.0 < value < 180.0:
            parser.error(f"{name} must be between 0 and 180 degrees, not {value}")
    if args.reference_width is not None and (args.reference_width < 2 or args.reference_width % 2):
        parser.error(f"--reference-width must be even and at least 2, not {args.reference_width}: "
                     "a preview is twice as wide as it is high")

    # `Path.exists()` follows symlinks, so it is False for a dangling one, which is still in the
    # way.
    if args.out.is_symlink() and not args.out.exists():
        parser.error(f"--out is a symlink to nothing: {args.out}")
    if args.out.exists() and not args.out.is_dir():
        parser.error(f"--out must be a directory, and {args.out} is not one")
    if not args.out.parent.is_dir():
        parser.error(f"--out's parent must be an existing directory, and {args.out.parent} is not")
    # The two names `write_dataset` swaps through. A file there would fail the swap after the whole
    # render, and a symlink would have it write into a directory nobody named.
    for hidden in (f".{args.out.name}.partial", f".{args.out.name}.replaced"):
        beside = args.out.parent / hidden
        if beside.is_symlink() or (beside.exists() and not beside.is_dir()):
            parser.error(f"{beside} is in the way and is not a directory this can clear")

    # Read before anything renders, so that an unusable `--panorama` costs nothing.
    try:
        panorama = (read_panorama(args.panorama) if args.panorama is not None
                    else _checkerboard_panorama(2048, 1024))
    except ValueError as refusal:
        parser.error(str(refusal))
    # `type=float` accepts `nan` and `inf`. Refused here, where the message can name the flag.
    for name in ("k1", "k2", "k3", "p1", "p2"):
        value = getattr(args, name)
        if not math.isfinite(value):
            parser.error(f"--{name} {value} is not a measurement: a distortion coefficient has to "
                         f"be finite")

    lens = lens_from_fov(args.hfov, args.vfov, args.width, args.height,
                         k1=args.k1, k2=args.k2, k3=args.k3, p1=args.p1, p2=args.p2)
    # `render_frame` would refuse this lens too, as a traceback. This is the same question asked
    # where the answer can be a sentence that names the coefficients.
    _, rayless = unusable_pixels(lens)
    if rayless:
        parser.error(
            f"{rayless} of {args.width * args.height} pixels of this frame have no ray behind "
            f"them: k1={args.k1} k2={args.k2} k3={args.k3} p1={args.p1} p2={args.p2} stops being "
            f"invertible inside a {args.width}x{args.height} frame at {args.hfov} by {args.vfov} "
            f"degrees")
    written = write_dataset(args.out, panorama, lens, _ring_of_poses(args.frames),
                            reference_width=args.reference_width)
    print(f"wrote {len(written)} frames and truth.json to {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
