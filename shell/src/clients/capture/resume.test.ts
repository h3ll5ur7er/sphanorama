// A capture interrupted by a phone call is only recoverable if the page knows to offer it back.
// These pin the two judgements the client makes about that: which project to offer, and what to
// say when the core refuses to give it back.
import { describe, expect, it } from 'vitest';

import type { ProjectId, ProjectSummary, StatusCode } from '../../../../contracts/ts/contracts';
import {
  askWhileNotSaving, describeResumeRefusal, photoStorage, resumableProject, startOffer,
} from './resume';
import { describeFailure } from './status';

function project(id: number, hasSession: boolean, title = `sphere ${id}`,
                 sessionInAnotherTier = false, sessionUnreadable = false): ProjectSummary {
  return {
    id: id as ProjectId,
    title,
    nodesTotal: 0,
    nodesSatisfied: 0,
    hasSession,
    sessionInAnotherTier,
    sessionUnreadable,
  };
}

function elsewhere(id: number): ProjectSummary {
  return project(id, true, `sphere ${id}`, true);
}

function unreadable(id: number): ProjectSummary {
  return project(id, true, `sphere ${id}`, false, true);
}

describe('resumableProject', () => {
  it('offers nothing when no project has been captured into', () => {
    expect(resumableProject([])).toBeNull();
    expect(resumableProject([project(1, false), project(2, false)])).toBeNull();
  });

  it('offers the project that has a session written down', () => {
    expect(resumableProject([project(1, false), project(2, true)])).toBe(2);
  });

  it('offers the newest capture rather than whichever the store listed first', () => {
    // `DocumentHost.projectIds` walks a map, so the listing is in no order.
    expect(resumableProject([project(2, true), project(7, true), project(5, true)])).toBe(7);
  });

  it('is not hidden by a project made after it that was never captured into', () => {
    expect(resumableProject([project(4, true), project(9, false)])).toBe(4);
  });

  it('passes over a capture without photos here, which could not go on', () => {
    expect(resumableProject([project(4, true), elsewhere(9)])).toBe(4);
    expect(resumableProject([elsewhere(9), project(4, true), project(2, true)])).toBe(4);
    expect(resumableProject([elsewhere(3), elsewhere(9)])).toBeNull();
  });

  it('passes over a capture this build cannot read, which it would only refuse', () => {
    expect(resumableProject([project(4, true), unreadable(9)])).toBe(4);
    expect(resumableProject([unreadable(9)])).toBeNull();
  });
});

describe('describeResumeRefusal', () => {
  const said = (code: StatusCode, detail = 'the raw detail') =>
    describeResumeRefusal({ code, component: 'X', detail });

  it('names the resume, so the reason is not read as a failure of whatever comes next', () => {
    for (const code of ['Unsupported', 'Busy', 'NotFound', 'Internal', 'SensorUnavailable'] as const) {
      expect(said(code).message).toMatch(/^Could not resume that capture\. /);
    }
  });

  it('says what each refusal means to whoever holds the phone, not what the core calls it', () => {
    expect(said('Unsupported').message).toMatch(/another version of this app.*kept/i);
    expect(said('Busy').message).toMatch(/open in another tab.*close that tab/i);
    expect(said('NotFound').message).toMatch(/not on this phone any more/i);
    expect(said('FailedPrecondition').message).toMatch(/photos are not on this phone any more/i);
    for (const code of ['Unsupported', 'Busy', 'NotFound', 'FailedPrecondition'] as const) {
      expect(said(code).message).not.toMatch(/raw detail/);
    }
    // What nobody expected is said as it came, and that nothing is lost by it.
    expect(said('Internal').message).toMatch(/raw detail.*kept/);
  });

  it('keeps the offer up exactly where the sentence says to try again', () => {
    // A document this build cannot read, a capture or its photos that were deleted, and a device that
    // cannot tell where it points: no press changes those (ADR 0039, ADR 0044).
    for (const code of ['Unsupported', 'NotFound', 'FailedPrecondition', 'SensorUnavailable'] as const) {
      expect(said(code).offerAgain).toBe(false);
      expect(said(code).message).not.toMatch(/try again/i);
    }
    for (const code of ['Busy', 'StorageQuotaExceeded', 'Internal'] as const) {
      expect(said(code).offerAgain).toBe(true);
      expect(said(code).message).toMatch(/try again/i);
    }
  });

  it('still offers a new capture, except on a device that can make none', () => {
    expect(said('Unsupported').offerFresh).toBe(true);
    expect(said('SensorUnavailable').offerFresh).toBe(false);
    expect(said('SensorUnavailable').message).toMatch(/kept/i);
  });
});

describe('photoStorage', () => {
  it('tells a file of the page\'s own from none at all, since only one is about another tab', () => {
    // Handed the remote's own answers rather than two booleans, so which of them it reads is pinned
    // here and not left to the page's call.
    const remote = (canSpill: boolean, holdsResidentTier: boolean) =>
      ({ canSpill: () => canSpill, holdsResidentTier: () => holdsResidentTier });
    expect(photoStorage(remote(true, true))).toBe('kept');
    expect(photoStorage(remote(true, false))).toBe('own');
    // The worker reports no tier as not resident.
    expect(photoStorage(remote(false, false))).toBe('none');
    expect(photoStorage(remote(false, true))).toBe('none');
  });
});

const NEW_ONLY = 'Start a new capture. Your phone may ask to use its camera and motion sensors.';
const RESUME_OR_NEW = 'Resume the last capture, or start a new one.';

describe('startOffer', () => {
  it('offers the newest capture with a session, and says both ways on', () => {
    const listed = { ok: true as const, value: [project(1, true), project(3, true)] };
    const offer = startOffer(listed, null, 'kept');
    expect(offer.resume).toBe(3);
    expect(offer.message).toBe(
      RESUME_OR_NEW,
    );
  });

  it('says a capture is waiting where this page holds a tier of its own', () => {
    // A page that did not get the resident tier — a second tab, or a tab opened while the last
    // one's worker was still letting go of it (ADR 0063) — sees the resident tier's capture as in
    // another tier, and is not offered it. It is still on disk, and a reload with the other tab
    // closed offers it, so the line says so rather than that there is nothing (ADR 0083).
    const waiting = [project(1, false), elsewhere(3)];
    const fallback = startOffer({ ok: true, value: waiting }, null, 'own');
    expect(fallback.resume).toBeNull();
    // "May": a capture in another tier can as well be one nobody will hold again — an older one
    // the resident tier no longer holds, or another fallback tier's — and the page cannot tell
    // which, so it says what a reload would find out rather than that it would resume.
    expect(fallback.message).toMatch(/a capture may be waiting/i);
    expect(fallback.message).toContain('reload');
    expect(fallback.message).not.toBe(NEW_ONLY);

    // On the resident tier a capture in another tier is a fallback tier's, which nobody will
    // ever hold again, so there is nothing to say about it.
    const resident = startOffer({ ok: true, value: waiting }, null, 'kept');
    expect(resident.message).toBe(NEW_ONLY);
    // Nor where the fallback page has nothing in another tier.
    const nothing = startOffer({ ok: true, value: [project(1, false)] }, null, 'own');
    expect(nothing.message).toBe(NEW_ONLY);
    // And an offer is an offer, whichever tier the page holds.
    const offered = startOffer({ ok: true, value: [project(2, true), elsewhere(3)] }, null, 'own');
    expect(offered.resume).toBe(2);
    expect(offered.message).toBe(
      RESUME_OR_NEW,
    );
  });

  it('offers a new capture alone when nothing was captured into', () => {
    const offer = startOffer({ ok: true, value: [project(1, false)] }, null, 'kept');
    expect(offer.resume).toBeNull();
    expect(offer.message).toBe(NEW_ONLY);
  });

  it('asks nothing before a new capture whose photos are kept, whatever is stored', () => {
    const status = { code: 'Internal', component: 'ProjectManager', detail: 'refused' } as const;
    for (const offer of [
      startOffer({ ok: true, value: [] }, null, 'kept'),
      startOffer({ ok: true, value: [project(3, true), unreadable(4), elsewhere(5)] }, null, 'kept'),
      startOffer({ ok: false, status }, null, 'kept'),
    ]) {
      expect(offer.question).toBeNull();
    }
  });

  it('says a capture on a tier of the page\'s own will be lost', () => {
    // A second tab, or one opened while the last was still closing (ADR 0063).
    const status = { code: 'Internal', component: 'ProjectManager', detail: 'refused' } as const;
    for (const offer of [
      startOffer({ ok: true, value: [] }, null, 'own'),
      startOffer({ ok: true, value: [unreadable(2), elsewhere(3)] }, null, 'own'),
      startOffer({ ok: false, status }, null, 'own'),
    ]) {
      expect(offer.question).toMatchObject({ go: 'Start anyway', stay: 'Not now' });
      expect(offer.question?.text).toMatch(/lost/);
    }
  });

  it('says a capture will be lost where there is nowhere to keep photos, whatever is stored', () => {
    // It is lost on a close as surely as on a tier of the page's own, and there is no other tab to
    // blame for it.
    for (const listed of [[], [unreadable(2)]]) {
      const { question } = startOffer({ ok: true, value: listed }, null, 'none');
      expect(question).toMatchObject({ go: 'Start anyway', stay: 'Not now' });
      expect(question?.text).toMatch(/lost/);
      expect(question?.text).not.toMatch(/other tab/i);
    }
    // And no hint of a capture that closing another tab would bring back.
    expect(startOffer({ ok: true, value: [elsewhere(3)] }, null, 'none').message)
      .toBe(NEW_ONLY);
  });

  it('asks when nothing is being saved, on top of what there is to ask anyway', () => {
    const asked = askWhileNotSaving(null);
    expect(asked).toMatchObject({ go: 'Start anyway', stay: 'Not now' });
    expect(asked.text).toMatch(/nothing is being saved/i);
    const { question } = startOffer({ ok: true, value: [] }, null, 'none');
    expect(askWhileNotSaving(question).text).toMatch(/nothing is being saved.*no place to keep photos/i);
  });

  it('does not read a listing that failed as one with nothing to resume', () => {
    // The line says that it could not tell, instead of "start a new capture" (ADR 0078).
    const status = {
      code: 'StorageQuotaExceeded', component: 'ProjectManager', detail: 'full',
    } as const;
    const offer = startOffer({ ok: false, status }, null, 'kept');
    expect(offer.resume).toBeNull();
    expect(offer.message).toContain('could not tell whether a capture is waiting');
    // Named the way every other failure on the page is, not as a raw code.
    expect(offer.message).toContain(describeFailure(status));
    expect(offer.message).not.toContain('StorageQuotaExceeded');
    expect(offer.message).toMatch(/reload/i);
    expect(offer.message).not.toBe(NEW_ONLY);
  });

  it('does not read a store that could not be loaded as one with nothing in it', () => {
    // The worker's document store starts empty when its database will not open, so the listing
    // succeeds with nothing in it while a capture may be waiting on disk (ADR 0078).
    const offer = startOffer({ ok: true, value: [] }, 'VersionError: the database is newer', 'kept');
    expect(offer.resume).toBeNull();
    expect(offer.message).toContain('could not tell whether a capture is waiting');
    // And what a new capture would be, as well as what it would cost: nothing is written down.
    expect(offer.message).toContain('would not be saved');
    expect(offer.message).toContain('VersionError: the database is newer');
    expect(offer.message).toMatch(/reload/i);
    expect(offer.message).not.toBe(NEW_ONLY);
  });
});
