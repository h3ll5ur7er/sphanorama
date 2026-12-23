// The per-cell strip: the core's order, with the automatic pick and any manual override named.
import { describe, expect, it } from 'vitest';

import { candidateStrip } from './candidates';
import type { Candidate, CandidateId } from '../../../../contracts/ts/contracts';

function candidate(id: number, sharpness: number, confidence = 1): Candidate {
  return {
    id,
    node: 1,
    frame: { id },
    pose: { confidence },
    quality: { sharpness, exposureAgreement: 1, motionBlur: 0, aggregate: sharpness },
  } as unknown as Candidate;
}

// Best-first, as CaptureSessionManager.Candidates hands them over.
const ranked = [candidate(7, 0.9), candidate(3, 0.5), candidate(9, 0.2)];

describe('candidateStrip', () => {
  it('passes over a frame whose pose was not measured, as the build does', () => {
    // At confidence zero a frame is paired with nothing and the solve drops it (ADR 0070). Marking
    // it would show a frame the panorama leaves out as the one it is made from.
    const unmeasuredFirst = [candidate(7, 0.9, 0), candidate(3, 0.5), candidate(9, 0.2)];
    const strip = candidateStrip(unmeasuredFirst, 0 as CandidateId);
    expect(strip.map((entry) => entry.isAutomaticPick)).toEqual([false, true, false]);
    expect(strip.map((entry) => entry.isInForce)).toEqual([false, true, false]);
  });

  it('falls back to the build\'s pick, not the first, when the chosen frame is gone', () => {
    const unmeasuredFirst = [candidate(7, 0.9, 0), candidate(3, 0.5), candidate(9, 0.2)];
    const strip = candidateStrip(unmeasuredFirst, 42 as CandidateId);
    expect(strip.map((entry) => entry.isInForce)).toEqual([false, true, false]);
  });

  it('keeps the first when no frame of the cell was measured', () => {
    const noneMeasured = [candidate(7, 0.9, 0), candidate(3, 0.5, 0)];
    const strip = candidateStrip(noneMeasured, 0 as CandidateId);
    expect(strip.map((entry) => entry.isAutomaticPick)).toEqual([true, false]);
    expect(strip.map((entry) => entry.isInForce)).toEqual([true, false]);
  });

  it('names the first as the automatic pick, because the core ranked it there', () => {
    // What "best" means is the quality engine's to say, so nothing is sorted here.
    const strip = candidateStrip(ranked, 0 as CandidateId);
    expect(strip.map((entry) => entry.candidate)).toEqual([7, 3, 9]);
    expect(strip[0].isAutomaticPick).toBe(true);
    expect(strip.filter((entry) => entry.isAutomaticPick)).toHaveLength(1);
  });

  it('shows the automatic pick as the one in force when nobody has chosen', () => {
    const strip = candidateStrip(ranked, 0 as CandidateId);
    expect(strip[0].isInForce).toBe(true);
    expect(strip.filter((entry) => entry.isInForce)).toHaveLength(1);
  });

  it('moves what is in force to a manual choice without reordering the strip', () => {
    // A strip that reshuffled when you picked something would lose the comparison you were making.
    const strip = candidateStrip(ranked, 9 as CandidateId);
    expect(strip.map((entry) => entry.candidate)).toEqual([7, 3, 9]);
    expect(strip[2].isInForce).toBe(true);
    expect(strip[0].isInForce).toBe(false);
    // The automatic pick is still named, because that is what the override is against.
    expect(strip[0].isAutomaticPick).toBe(true);
  });

  it('falls back to the automatic pick when the selection names a frame that is gone', () => {
    // A retake forgets a cell's candidates, and a selection recorded against one of them outlives
    // it. Showing nothing in force would say the cell has no frame.
    const strip = candidateStrip(ranked, 404 as CandidateId);
    expect(strip[0].isInForce).toBe(true);
  });

  it('keeps zero meaning "nobody has chosen" even against a candidate that claims that id', () => {
    // No candidate has id 0 in the core, but the wire lets one through, and a plain membership test
    // would then turn "nobody has chosen" into "*this* row is in force".
    const withZero = [candidate(0, 0.9), candidate(3, 0.5)];
    const strip = candidateStrip(withZero, 0 as CandidateId);
    expect(strip[0].isInForce).toBe(true);      // the ranking's own pick, which happens to be it
    expect(strip[0].isAutomaticPick).toBe(true);
    // In force as the ranking's pick: put it second and nothing selects it.
    const reversed = candidateStrip([candidate(3, 0.5), candidate(0, 0.9)], 0 as CandidateId);
    expect(reversed[0].isInForce).toBe(true);
    expect(reversed[1].isInForce).toBe(false);
  });

  it('treats the zero the core answers for an unchosen cell as no choice at all', () => {
    // `GetSelection` answers zero for "nobody has chosen here" (ADR 0040), and it arrives
    // untranslated.
    const strip = candidateStrip(ranked, 0 as CandidateId);
    expect(strip[0].isInForce).toBe(true);
    expect(strip.filter((entry) => entry.isInForce)).toHaveLength(1);
  });

  it('marks nothing in force when the recorded selection could not be read', () => {
    // Falling back to the ranking would say "this is what the build will use" about a cell whose
    // override nobody could read (ADR 0040).
    const strip = candidateStrip(ranked, 'unreadable');
    expect(strip.map((entry) => entry.candidate)).toEqual([7, 3, 9]);
    expect(strip.filter((entry) => entry.isInForce)).toHaveLength(0);
    // The automatic pick is a fact about the ranking, which was read fine.
    expect(strip[0].isAutomaticPick).toBe(true);
  });

  it('is empty rather than broken for a cell nobody has captured', () => {
    expect(candidateStrip([], 0 as CandidateId)).toEqual([]);
    expect(candidateStrip([], 7 as CandidateId)).toEqual([]);
    expect(candidateStrip([], 'unreadable')).toEqual([]);
  });
});
