/**
 * A cell's photos as a strip to choose from, in the order of `IFrameQualityEngine::Rank`. In force is the
 * one somebody picked, and else the automatic pick, which is what a build takes (UC-3, ADR 0070).
 */
import type { Candidate, CandidateId } from '../../../../contracts/ts/contracts';

/**
 * Which candidate the core has recorded for a cell, or `unreadable` when that could not be read. Zero is
 * the core's word for "nobody has chosen" (ADR 0040).
 */
export type Recorded = CandidateId | 'unreadable';

export interface StripEntry {
  candidate: CandidateId;
  /** What the build uses unless somebody says otherwise: see `automaticPick`. */
  isAutomaticPick: boolean;
  /** What the build will actually use: the manual choice, or the automatic pick. */
  isInForce: boolean;
}

/**
 * The build's pick where nobody chose: the best of those whose pose was measured, and the best of all where
 * none was. At confidence zero a frame is paired with nothing, and the solve drops it (ADR 0070). A copy of
 * the rule in `PanoramaBuildManager::Start`: the two change together.
 */
function automaticPick(ranked: readonly Candidate[]): Candidate | undefined {
  return ranked.find((c) => c.pose.confidence > 0) ?? ranked[0];
}

/**
 * The candidate the strip marks as in force. A selection can outlive the frame it names, since a
 * retake forgets a cell's frames, and the build then falls back to its own pick. Nothing is marked
 * when the selection could not be read: the panel's heading says so.
 */
function honouredId(
  ranked: readonly Candidate[], selected: Recorded): CandidateId | undefined {
  if (selected === 'unreadable') return undefined;
  // Before the membership test, because the wire lets a candidate with id 0 through, and zero would
  // then select it instead of meaning that nobody has chosen.
  if (selected === 0) return automaticPick(ranked)?.id;
  if (ranked.some((c) => c.id === selected)) return selected;
  return automaticPick(ranked)?.id;
}

export function candidateStrip(
  ranked: readonly Candidate[], selected: Recorded,
): StripEntry[] {
  const honoured = honouredId(ranked, selected);
  const automatic = automaticPick(ranked);

  return ranked.map((candidate) => ({
    candidate: candidate.id,
    isAutomaticPick: candidate === automatic,
    isInForce: candidate.id === honoured,
  }));
}
