/**
 * How to read the core's answer about coverage, in one place, so that the rings in the picture and the
 * map in the panel cannot show one cell differently. What counts as covered is decided by
 * `ICoveragePlannerEngine::Evaluate` (ADR 0027).
 */
import type { CoverageState, NodeId } from '../../../contracts/ts/contracts';

/** The cells still wanting a capture, as a set, built once per render rather than per cell. */
export function holesOf(coverage: CoverageState): Set<number> {
  return new Set<number>(coverage.holes as readonly number[]);
}

/** Whether this cell already holds a capture. */
export function isCovered(holes: Set<number>, node: NodeId): boolean {
  return !holes.has(node as number);
}

/** The coverage once this cell is done too, for as long as the core's own answer is on its way. */
export function withCaptured(coverage: CoverageState, node: NodeId): CoverageState {
  if (isCovered(holesOf(coverage), node)) return coverage;
  return {
    ...coverage,
    nodesSatisfied: coverage.nodesSatisfied + 1,
    holes: coverage.holes.filter((hole) => hole !== node),
  };
}
