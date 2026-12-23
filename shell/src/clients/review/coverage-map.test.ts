// Where each cell sits on a flat map, and which of them still need a frame. What is drawn there is
// reviewed by eye.
import { describe, expect, it } from 'vitest';

import { mapCoverage } from './coverage-map';
import type { CapturePlan, CoverageNode, CoverageState, NodeId } from '../../../../contracts/ts/contracts';

/** A cell aimed by azimuth and elevation, built the way the core's FromAzimuthElevation builds. */
function cell(id: NodeId, azimuthDeg: number, elevationDeg: number): CoverageNode {
  const az = (azimuthDeg * Math.PI) / 360;
  const el = (elevationDeg * Math.PI) / 360;
  // Yaw about +Y then pitch about +X, the composition the core plans in, with the terms that are
  // zero left out.
  const cosAz = Math.cos(az),
    sinAz = Math.sin(az);
  const cosEl = Math.cos(el),
    sinEl = Math.sin(el);
  return {
    id,
    targetOrientation: {
      w: cosAz * cosEl,
      x: cosAz * sinEl,
      y: sinAz * cosEl,
      z: -sinAz * sinEl,
    },
    acceptanceConeDeg: 5,
    ringIndex: 0,
  };
}

function plan(...nodes: CoverageNode[]): CapturePlan {
  return { nodes } as CapturePlan;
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

const nothingCovered = coverage();

describe('mapCoverage', () => {
  it('puts the cell straight ahead in the middle of the map', () => {
    // Ahead is the centre, so the seam falls behind the user.
    const [ahead] = mapCoverage(plan(cell(1 as NodeId, 0, 0)), nothingCovered);
    expect(ahead.x).toBeCloseTo(0.5, 6);
    expect(ahead.y).toBeCloseTo(0.5, 6);
  });

  it('puts up at the top and down at the bottom', () => {
    const [up, down] = mapCoverage(plan(cell(1 as NodeId, 0, 90), cell(2 as NodeId, 0, -90)), nothingCovered);
    expect(up.y).toBeCloseTo(0, 6);
    expect(down.y).toBeCloseTo(1, 6);
  });

  it('puts the cell you turn right to reach on the right of the map', () => {
    // Turning the phone right swings the looking direction toward +X, which is *decreasing* azimuth
    // in this project's convention. A mirrored map passes every test about spacing or symmetry.
    const [right, left] = mapCoverage(
      plan(cell(1 as NodeId, -45, 0), cell(2 as NodeId, 45, 0)),
      nothingCovered,
    );
    expect(right.x).toBeGreaterThan(0.5);
    expect(left.x).toBeLessThan(0.5);
  });

  it('spreads a full turn across the whole width', () => {
    // Which way round as well as how far apart, since a mirror keeps the spacing.
    const cells = mapCoverage(
      plan(cell(1 as NodeId, -90, 0), cell(2 as NodeId, 0, 0), cell(3 as NodeId, 90, 0)),
      nothingCovered,
    );
    expect(cells[0].x).toBeCloseTo(0.75, 6);
    expect(cells[1].x).toBeCloseTo(0.5, 6);
    expect(cells[2].x).toBeCloseTo(0.25, 6);
  });

  it('keeps every cell on the map, including the one behind the user', () => {
    // A cell landing at exactly 0 or 1 is on the map rather than off it.
    for (const azimuth of [179, -179, 180]) {
      const [behind] = mapCoverage(plan(cell(1 as NodeId, azimuth, 0)), nothingCovered);
      expect(behind.x).toBeGreaterThanOrEqual(0);
      expect(behind.x).toBeLessThanOrEqual(1);
    }
  });

  it("puts the wrap seam at the map's edge, not down its middle", () => {
    // The panel marks straight ahead down the middle, and leaves the seam to the map's own border.
    for (const azimuth of [180, -180]) {
      const [behind] = mapCoverage(plan(cell(1 as NodeId, azimuth, 0)), nothingCovered);
      expect(Math.min(behind.x, 1 - behind.x)).toBeCloseTo(0, 6);
    }
  });

  it('marks the cells the core called holes and no others', () => {
    // Which cells are holes is the planner's answer, not a threshold worked out here.
    const covered = mapCoverage(plan(cell(1 as NodeId, 0, 0), cell(2 as NodeId, 30, 0)), coverage(2));
    expect(covered.find((c) => c.node === 1)?.state).toBe('covered');
    expect(covered.find((c) => c.node === 2)?.state).toBe('hole');
  });
});
