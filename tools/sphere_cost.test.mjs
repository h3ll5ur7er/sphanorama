import { describe, expect, it } from 'vitest';

import { judge } from './sphere_cost.mjs';

const faults = (spent, limits) =>
  Object.fromEntries(judge(spent, limits).map(({ what, fault }) => [what, fault]));

describe('what a sphere may cost', () => {
  const limits = { Features: 100, Projecting: 50 };

  it('takes what is at its limit and not what is past it', () => {
    expect(faults({ Features: 100, Projecting: 50.1 }, limits)).toEqual({
      Features: null,
      Projecting: 'OVER',
    });
  });

  it('does not take a stage that nobody gave a limit', () => {
    expect(faults({ Features: 100, Projecting: 50, Blending: 1 }, limits).Blending).toBe('HAS NO LIMIT');
  });

  it('does not take a stage that is missing for a cheap one', () => {
    expect(faults({ Features: 100 }, limits).Projecting).toBe('DID NOT RUN');
  });
});
