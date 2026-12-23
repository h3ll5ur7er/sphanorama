// Whatever the core refuses with, a person reads what it means to them, and the console has the rest.
import { afterEach, expect, it, vi } from 'vitest';

import type { Status, StatusCode } from '../../../../contracts/ts/contracts';
import { BUILDING, FILLING, READING, refused, STARTING } from './refusals';

afterEach(() => {
  vi.restoreAllMocks();
});

const CODES: StatusCode[] = [
  'InvalidArgument',
  'NotFound',
  'FailedPrecondition',
  'Cancelled',
  'Unsupported',
  'FrameStoreExhausted',
  'StorageQuotaExceeded',
  'Busy',
  'RegistrationFailed',
  'InsufficientCoverage',
  'CodecFailure',
  'Internal',
];

it.each([
  ['a start', STARTING],
  ['a build', BUILDING],
  ['a picture', READING],
  ['a fill', FILLING],
])('never says to a person what the core said of %s', (_what, meanings) => {
  const logged = vi.spyOn(console, 'error').mockImplementation(() => {});
  for (const code of CODES) {
    const status: Status = { code, component: 'SomeEngine', detail: 'frame 12 is not RGBA8' };
    const said = refused('It stopped.', status, meanings);
    // What happened, what it means and what to do.
    expect(said, code).toMatch(/^It stopped\. [A-Z].*\.$/);
    expect(said, code).not.toMatch(new RegExp(`frame 12|SomeEngine|${code}`));
    expect(logged).toHaveBeenLastCalledWith('sphanorama: It stopped.', status);
  }
});

it('has something to say where the core gave no status', () => {
  vi.spyOn(console, 'error').mockImplementation(() => {});
  expect(refused('It stopped.', undefined)).toMatch(/^It stopped\. Something in the app failed/);
});
