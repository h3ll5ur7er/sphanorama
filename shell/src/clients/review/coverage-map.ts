/**
 * The sphere as a flat map: where each planned cell sits, and which are still open. Equirectangular,
 * because straight lines of azimuth and elevation show at a glance which one that is. Whether a cell is
 * covered is `ICoveragePlannerEngine::Evaluate`'s answer.
 */
import type { CapturePlan, CoverageState, NodeId } from '../../../../contracts/ts/contracts';
import { aimOf } from '../spherical';
import { holesOf, isCovered } from '../coverage';

export interface MappedCell {
  node: NodeId;
  /** Fraction of the map's width, 0 at the left edge. Straight ahead is the middle. */
  x: number;
  /** Fraction of the map's height, 0 at the top. Straight up is the top. */
  y: number;
  state: 'covered' | 'hole';
}

export function mapCoverage(plan: CapturePlan, coverage: CoverageState): MappedCell[] {
  const holes = holesOf(coverage);
  return plan.nodes.map((node) => {
    const { azimuthDeg, elevationDeg } = aimOf(node.targetOrientation);
    return {
      node: node.id,
      // Ahead in the middle, so the seam falls behind the user. Counted *down* from 180 because
      // azimuth increases to the left in this project's convention: counting up draws the sphere
      // mirrored.
      x: ((((180 - azimuthDeg) % 360) + 360) % 360) / 360,
      y: (90 - elevationDeg) / 180,
      state: isCovered(holes, node.id) ? 'covered' : 'hole',
    };
  });
}
