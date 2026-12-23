import { describe, expect, it } from 'vitest';

import { planOverlay, type OverlayInput } from './overlay';
import type {
  CapturePlan,
  CoverageNode,
  CoverageState,
  NodeId,
  Quat,
} from '../../../../contracts/ts/contracts';
import type { ViewfinderFit } from './sighting';

const LENS = { horizontalFovDeg: 66, verticalFovDeg: 52 };

function attitude(azimuthDeg: number, elevationDeg: number): Quat {
  const yaw = (azimuthDeg * Math.PI) / 360;
  const pitch = (elevationDeg * Math.PI) / 360;
  const [cy, sy] = [Math.cos(yaw), Math.sin(yaw)];
  const [cp, sp] = [Math.cos(pitch), Math.sin(pitch)];
  return { w: cy * cp, x: cy * sp, y: sy * cp, z: -sy * sp };
}

function cell(id: number, azimuthDeg: number, elevationDeg: number): CoverageNode {
  return {
    id,
    targetOrientation: attitude(azimuthDeg, elevationDeg),
    acceptanceConeDeg: 5,
    ringIndex: 0,
  } as unknown as CoverageNode;
}

function plan(...nodes: CoverageNode[]): CapturePlan {
  return { nodes, spec: LENS } as unknown as CapturePlan;
}

function coverage(...holes: number[]): CoverageState {
  return {
    nodesTotal: 0,
    nodesSatisfied: 0,
    coveredSolidAngleFraction: 0,
    holes: holes as NodeId[],
    underOverlapped: [],
  };
}

const ahead = attitude(0, 0);

describe('planOverlay', () => {
  it('rings only the cells that are actually in the picture', () => {
    const overlay = planOverlay({
      plan: plan(cell(1, 0, 0), cell(2, 180, 0)),
      coverage: coverage(1, 2),
      attitude: ahead,
      targetNode: 1 as NodeId,
    });
    expect(overlay.rings.map((ring) => ring.node)).toEqual([1]);
  });

  it('fills the ring of a cell that has been captured and leaves a hole empty', () => {
    const overlay = planOverlay({
      plan: plan(cell(1, -10, 0), cell(2, 10, 0)),
      coverage: coverage(2), // cell 1 captured, cell 2 still a hole
      attitude: ahead,
      targetNode: 2 as NodeId,
    });
    expect(overlay.rings.find((ring) => ring.node === 1)?.fill).toBe(1);
    expect(overlay.rings.find((ring) => ring.node === 2)?.fill).toBe(0);
  });

  it('fills the cell being aimed at part way, for a hold that is under way', () => {
    const overlay = planOverlay({
      plan: plan(cell(1, 0, 0)),
      coverage: coverage(1),
      attitude: ahead,
      targetNode: 1 as NodeId,
      holding: 0.4,
    });
    expect(overlay.rings[0].fill).toBeCloseTo(0.4, 9);
  });

  it('keeps a hold inside the range the ring can draw, whatever it is handed', () => {
    // The arc is a fraction of the circumference: past 1 it runs the wrong side of the circle.
    const ringFor = (holding: number) =>
      planOverlay({
        plan: plan(cell(1, 0, 0)),
        coverage: coverage(1),
        attitude: ahead,
        targetNode: 1 as NodeId,
        holding,
      }).rings[0].fill;

    expect(ringFor(1.15), 'an overshooting hold drew more than a full ring').toBe(1);
    expect(ringFor(-0.2), 'a negative hold drew a ring past its own start').toBe(0);
    // `Math.max(0, NaN)` is `NaN`, and the browser discards a dash offset of "NaN".
    expect(ringFor(Number.NaN), 'a NaN hold left the ring frozen at its last value').toBe(0);
  });

  it('does not let a hold overwrite a cell that is already captured', () => {
    const overlay = planOverlay({
      plan: plan(cell(1, 0, 0)),
      coverage: coverage(), // nothing is a hole: cell 1 is captured
      attitude: ahead,
      targetNode: 1 as NodeId,
      holding: 0.4,
    });
    expect(overlay.rings[0].fill).toBe(1);
  });

  it('marks which ring is the one being aimed at', () => {
    const overlay = planOverlay({
      plan: plan(cell(1, -10, 0), cell(2, 10, 0)),
      coverage: coverage(1, 2),
      attitude: ahead,
      targetNode: 2 as NodeId,
    });
    expect(overlay.rings.find((ring) => ring.node === 2)?.isTarget).toBe(true);
    expect(overlay.rings.find((ring) => ring.node === 1)?.isTarget).toBe(false);
  });

  it('puts the rings where the sighting puts them', () => {
    const overlay = planOverlay({
      plan: plan(cell(1, 0, 0)),
      coverage: coverage(1),
      attitude: ahead,
      targetNode: 1 as NodeId,
    });
    expect(overlay.rings[0].x).toBeCloseTo(0.5, 6);
    expect(overlay.rings[0].y).toBeCloseTo(0.5, 6);
  });

  it('tells a captured ring from one the user has held on, though both are full', () => {
    // The stylesheet colours them apart.
    const done = planOverlay({
      plan: plan(cell(1, 0, 0)),
      coverage: coverage(),
      attitude: ahead,
      targetNode: 1 as NodeId,
    });
    expect(done.rings[0].fill).toBe(1);
    expect(done.rings[0].captured).toBe(true);

    const held = planOverlay({
      plan: plan(cell(1, 0, 0)),
      coverage: coverage(1),
      attitude: ahead,
      targetNode: 1 as NodeId,
      holding: 1,
    });
    expect(held.rings[0].fill).toBe(1);
    expect(held.rings[0].captured).toBe(false);
  });

  it('raises an arrow only when the cell to go to is out of sight', () => {
    const inView = planOverlay({
      plan: plan(cell(1, 0, 0)),
      coverage: coverage(1),
      attitude: ahead,
      targetNode: 1 as NodeId,
    });
    expect(inView.arrow).toBeNull();

    const behind = planOverlay({
      plan: plan(cell(1, 180, 0)),
      coverage: coverage(1),
      attitude: ahead,
      targetNode: 1 as NodeId,
    });
    expect(behind.arrow).not.toBeNull();
  });

  it('draws nothing at all rather than guessing when the plan names no lens', () => {
    // Through a frustum of zero width every marker lands on infinity.
    const overlay = planOverlay({
      plan: {
        nodes: [cell(1, 0, 0)],
        spec: { horizontalFovDeg: 0, verticalFovDeg: 0 },
      } as unknown as CapturePlan,
      coverage: coverage(1),
      attitude: ahead,
      targetNode: 1 as NodeId,
    });
    expect(overlay.rings).toEqual([]);
    expect(overlay.arrow).toBeNull();
  });

  it('says nothing about a target the plan does not contain', () => {
    const overlay = planOverlay({
      plan: plan(cell(1, 0, 0)),
      coverage: coverage(1),
      attitude: ahead,
      targetNode: 99 as NodeId,
    });
    expect(overlay.arrow).toBeNull();
    expect(overlay.rings.map((ring) => ring.node)).toEqual([1]);
  });
});

describe('planOverlay against the box the video is painted in', () => {
  // `object-fit: cover` crops the frame into a box of another shape, so a fraction of the frame is not
  // a fraction of the box.
  const PORTRAIT = { frameWidth: 960, frameHeight: 1280, boxWidth: 900, boxHeight: 1650 };

  it('keeps the cell being aimed at under the reticle, whatever the box', () => {
    const overlay = planOverlay({
      plan: plan(cell(1, 0, 0)),
      coverage: coverage(1),
      attitude: ahead,
      targetNode: 1 as NodeId,
      fit: PORTRAIT,
    });
    expect(overlay.rings[0].x).toBeCloseTo(0.5, 6);
    expect(overlay.rings[0].y).toBeCloseTo(0.5, 6);
  });

  it('pushes a marker out to where the crop actually put the thing it names', () => {
    const off = {
      plan: plan(cell(1, -10, 0)),
      coverage: coverage(1),
      attitude: ahead,
      targetNode: 1 as NodeId,
    };
    const unfitted = planOverlay(off);
    const fitted = planOverlay({ ...off, fit: PORTRAIT });

    expect(unfitted.rings[0].x).toBeGreaterThan(0.5);
    expect(fitted.rings[0].x).toBeGreaterThan(unfitted.rings[0].x);
  });
});

describe('planOverlay on a phone that is turned', () => {
  // The lens that `Begin` stores is named as the phone was held then, and the picture is as it is
  // held now.
  const LONG = 66;
  const SHORT = (2 * Math.atan(Math.tan((LONG * Math.PI) / 360) * 0.75) * 180) / Math.PI;
  const begun = {
    portrait: { horizontalFovDeg: SHORT, verticalFovDeg: LONG },
    landscape: { horizontalFovDeg: LONG, verticalFovDeg: SHORT },
  };
  const held = {
    portrait: { frameWidth: 960, frameHeight: 1280, boxWidth: 412, boxHeight: 915 },
    landscape: { frameWidth: 1280, frameHeight: 960, boxWidth: 915, boxHeight: 412 },
  };
  const ways = ['portrait', 'landscape'] as const;

  for (const start of ways) {
    for (const now of ways) {
      it(`puts a cell where a ${now} picture shows it, in a capture begun in ${start}`, () => {
        const fit = held[now];
        const { rings } = planOverlay({
          plan: { nodes: [cell(1, -7, 9)], spec: begun[start] } as unknown as CapturePlan,
          coverage: coverage(1),
          attitude: ahead,
          targetNode: 1 as NodeId,
          fit,
        });
        // The same pinhole both ways: 1280 pixels across 66 degrees, scaled as `cover` scales it.
        const focal =
          (640 / Math.tan((LONG * Math.PI) / 360)) *
          Math.max(fit.boxWidth / fit.frameWidth, fit.boxHeight / fit.frameHeight);
        const [round, up] = [(7 * Math.PI) / 180, (9 * Math.PI) / 180];
        expect(rings[0].x * fit.boxWidth).toBeCloseTo(fit.boxWidth / 2 + focal * Math.tan(round), 3);
        expect(rings[0].y * fit.boxHeight).toBeCloseTo(
          fit.boxHeight / 2 - (focal * Math.tan(up)) / Math.cos(round),
          3,
        );
      });
    }
  }

  it('keeps the lens as planned until the picture has a size', () => {
    const at = (fit?: ViewfinderFit) =>
      planOverlay({
        plan: { nodes: [cell(1, -7, 9)], spec: begun.portrait } as unknown as CapturePlan,
        coverage: coverage(1),
        attitude: ahead,
        targetNode: 1 as NodeId,
        fit,
      }).rings[0];
    const unmeasured = at({ frameWidth: 0, frameHeight: 0, boxWidth: 915, boxHeight: 412 });
    expect({ x: unmeasured.x, y: unmeasured.y }).toEqual({ x: at().x, y: at().y });
  });
});

describe('the arrow to a cell out of sight', () => {
  const pointing = (over: Partial<OverlayInput>) =>
    planOverlay({
      plan: plan(cell(1, 180, 0)),
      coverage: coverage(1),
      attitude: ahead,
      targetNode: 1 as NodeId,
      ...over,
    }).arrow;

  it('says how far the phone has to turn, not just which way', () => {
    expect(pointing({ plan: plan(cell(1, -95, 0)) })?.awayDeg).toBeCloseTo(95, 3);
    expect(pointing({ plan: plan(cell(1, -170, 0)) })?.awayDeg).toBeCloseTo(170, 3);
  });

  // The phone turned about the axis it looks along, counter-clockwise to whoever holds it.
  const rolled = (deg: number): Quat => {
    const half = (deg * Math.PI) / 360;
    return { w: Math.cos(half), x: 0, y: 0, z: Math.sin(half) };
  };
  it.each([
    { where: 'to the right', target: cell(1, -100, 0), attitude: ahead, bearing: 90, side: [0.9, 0.5] },
    { where: 'to the left', target: cell(1, 100, 0), attitude: ahead, bearing: 270, side: [0.1, 0.5] },
    { where: 'above', target: cell(1, 0, 80), attitude: ahead, bearing: 0, side: [0.5, 0.1] },
    { where: 'below', target: cell(1, 0, -80), attitude: ahead, bearing: 180, side: [0.5, 0.9] },
    {
      where: 'above a phone rolled to the left',
      target: cell(1, 0, 80),
      attitude: rolled(90),
      bearing: 90,
      side: [0.9, 0.5],
    },
    {
      where: 'above a phone rolled to the right',
      target: cell(1, 0, 80),
      attitude: rolled(-90),
      bearing: 270,
      side: [0.1, 0.5],
    },
    {
      where: 'to the right of a phone held upside down',
      target: cell(1, -100, 0),
      attitude: rolled(180),
      bearing: 270,
      side: [0.1, 0.5],
    },
  ])('sits at the side of the picture that the cell is on: $where', ({ target, attitude, bearing, side }) => {
    const arrow = pointing({ plan: plan(target), attitude })!;
    // Turned both ways round, since straight up is 0 and 360.
    expect(Math.cos(((arrow.bearingDeg - bearing) * Math.PI) / 180)).toBeCloseTo(1, 6);
    expect(arrow.x).toBeCloseTo(side[0], 6);
    expect(arrow.y).toBeCloseTo(side[1], 6);
  });

  it('is placed on the screen, and not on the frame the screen crops', () => {
    const arrow = pointing({
      plan: plan(cell(1, -120, 0)),
      fit: { frameWidth: 960, frameHeight: 1280, boxWidth: 412, boxHeight: 915 },
    })!;
    expect(arrow.x).toBeCloseTo(0.9, 6);
  });

  it('points at a cell the camera sees and the screen has cropped away', () => {
    // 20 degrees off is inside a frame 52 degrees wide, and outside the middle of it that a tall
    // window shows. No ring can be seen there.
    const off = {
      plan: {
        ...plan(cell(1, -20, 0)),
        spec: { horizontalFovDeg: 52, verticalFovDeg: 66 },
      } as unknown as CapturePlan,
    };
    const box = { frameWidth: 960, frameHeight: 1280, boxWidth: 412, boxHeight: 915 };
    expect(pointing({ ...off, fit: { ...box, boxWidth: 686 } })).toBeNull();
    expect(pointing({ ...off, fit: box })?.bearingDeg).toBeCloseTo(90, 4);
  });
});

describe('the arrow once the cell in the circle has its photos', () => {
  const from = (over: Partial<OverlayInput>) =>
    planOverlay({
      plan: plan(cell(1, 0, 0), cell(2, 100, 0), cell(3, -60, 0), cell(4, 180, 0)),
      coverage: coverage(2, 3, 4),
      attitude: ahead,
      targetNode: 1 as NodeId,
      ...over,
    }).arrow;

  it('points at the nearest cell without any', () => {
    expect(from({})).toMatchObject({ node: 3 });
    expect(from({})?.bearingDeg).toBeCloseTo(90, 4);
    expect(from({ coverage: coverage(2, 4) })).toMatchObject({ node: 2 });
  });

  it('points at a cell that was asked for again before any other, and at the nearest of several', () => {
    const again = (...asked: number[]) => ({ asked: asked as NodeId[] });
    expect(from(again(4))).toMatchObject({ node: 4 });
    expect(from(again(4, 2))).toMatchObject({ node: 2 });
    expect(from({ ...again(4), pointedAt: 3 as NodeId }), 'it had pointed at another').toMatchObject({
      node: 4,
    });
    expect(from({ ...again(4), coverage: coverage(2, 3) }), 'it was captured since').toMatchObject({
      node: 3,
    });
  });

  it('points at the cell guidance names while that one has none, however near another is', () => {
    expect(from({ targetNode: 4 as NodeId })).toMatchObject({ node: 4 });
  });

  it('stays away while the nearest cell without photos can be seen', () => {
    // The one behind has none either, and its turn has not come.
    expect(
      from({ plan: plan(cell(1, 0, 0), cell(2, 15, 0), cell(3, 180, 0)), coverage: coverage(2, 3) }),
    ).toBeNull();
  });

  it('stays away when every cell has its photos', () => {
    expect(from({ coverage: coverage() })).toBeNull();
  });

  it('keeps to the cell it pointed at when another is as near', () => {
    // Between two of a ring a trembling hand is nearer to one and then to the other.
    const between = (deg: number, pointedAt?: number) =>
      from({
        plan: plan(cell(1, 0, 0), cell(2, 40, 0), cell(3, -40, 0)),
        coverage: coverage(2, 3),
        attitude: attitude(deg, 0),
        pointedAt: pointedAt as NodeId | undefined,
      });
    expect(between(0.2)).toMatchObject({ node: 2 });
    expect(between(-0.2)).toMatchObject({ node: 3 });
    expect(between(-0.2, 2)).toMatchObject({ node: 2 });
    expect(from({ pointedAt: 1 as NodeId }), 'the cell it pointed at was shot').toMatchObject({ node: 3 });
  });
});
