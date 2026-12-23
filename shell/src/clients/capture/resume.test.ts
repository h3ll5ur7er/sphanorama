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
    // The spill tier holds one capture's frames: `Begin` empties it, so the newest session is the
    // only one whose pixels are still down there (ADR 0034). Offering an older one would restore
    // a coverage map whose frames the tier no longer has. The store's listing is insertion-
    // ordered rather than sorted — `DocumentHost.projectIds` walks a Map — so the order it comes
    // back in is not the order they were made in, and identity is what says which is newer.
    expect(resumableProject([project(2, true), project(7, true), project(5, true)])).toBe(7);
  });

  it('is not hidden by a project made after it that was never captured into', () => {
    // `project.create` alone writes no session document, so a project without one never emptied
    // the tier and cannot be what is in it. Taking the newest project outright — rather than the
    // newest *with a session* — would answer "nothing to resume" for a capture that is still
    // there in full.
    expect(resumableProject([project(4, true), project(9, false)])).toBe(4);
  });

  it('offers the newest capture this tier holds, not a newer one in another tab\'s', () => {
    // A tab beside the one holding the resident tier captures into a tier of its own (ADR 0063),
    // and its capture can have the larger id. `Resume` refuses that one, and a refusal for the tier
    // keeps the offer up (ADR 0039), so offering it hid the capture this tier holds on every load
    // (ADR 0083).
    expect(resumableProject([project(4, true), elsewhere(9)])).toBe(4);
    expect(resumableProject([elsewhere(9), project(4, true), project(2, true)])).toBe(4);
  });

  it('offers nothing when every capture is in another tier', () => {
    // A new capture here empties this tier, which holds none of them, so nothing is lost by it.
    expect(resumableProject([elsewhere(3), elsewhere(9)])).toBeNull();
  });

  it('offers a capture this build cannot read only where no readable one in this tier is', () => {
    // Offered, it is refused as `Unsupported` and the offer is withdrawn, leaving a new capture,
    // which empties the tier a readable capture is in (ADR 0083). Offered alone, its refusal says
    // it is kept for a build that can read it (ADR 0039).
    expect(resumableProject([project(4, true), unreadable(9)])).toBe(4);
    expect(resumableProject([unreadable(9), elsewhere(12)])).toBe(9);
    expect(resumableProject([unreadable(3), unreadable(9)])).toBe(9);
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
    expect(said('FailedPrecondition').message).toMatch(/photos.*cannot be reached.*other tab/i);
    for (const code of ['Unsupported', 'Busy', 'NotFound', 'FailedPrecondition'] as const) {
      expect(said(code).message).not.toMatch(/raw detail/);
    }
    // What nobody expected is said as it came, and that nothing is lost by it.
    expect(said('Internal').message).toMatch(/raw detail.*kept/);
  });

  it('keeps the offer up exactly where the sentence says to try again', () => {
    // A document this build cannot read, a capture that was deleted, and a device that cannot tell
    // where it points are the three that no press changes (ADR 0039, ADR 0044).
    for (const code of ['Unsupported', 'NotFound', 'SensorUnavailable'] as const) {
      expect(said(code).offerAgain).toBe(false);
      expect(said(code).message).not.toMatch(/try again/i);
    }
    for (const code of ['Busy', 'FailedPrecondition', 'StorageQuotaExceeded', 'Internal'] as const) {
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

    // And where the only offer is a capture this build cannot read, which on a fallback page is
    // the only kind that can be offered: it stays on offer, and the line still says a reload may
    // find a capture this build can resume.
    const unreadableOnly =
      startOffer({ ok: true, value: [unreadable(2), elsewhere(5)] }, null, 'own');
    expect(unreadableOnly.resume).toBe(2);
    expect(unreadableOnly.message).toContain('may also be waiting');
    // Naming the offer as well, and apart from the hint: the line says which presses are on offer,
    // and the resume button is one of them.
    expect(unreadableOnly.message.startsWith(RESUME_OR_NEW)).toBe(true);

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

  it('asks before a new capture erases a stored one, and only then', () => {
    // A new capture empties the tier (ADR 0034), and nothing in the app makes another copy.
    const over = (projects: ProjectSummary[]) =>
      startOffer({ ok: true, value: projects }, null, 'kept').question;
    expect(over([])).toBeNull();
    expect(over([project(1, false)])).toBeNull();
    // One in another tier is not what this page's new capture empties.
    expect(over([elsewhere(3)])).toBeNull();
    expect(over([project(3, true)])).toMatchObject({ go: 'Erase and start new', stay: 'Keep it' });
    expect(over([project(3, true)])?.text).toMatch(/erases the last one/);
    // One kept for a newer version is erased as surely as one this version can read.
    expect(over([unreadable(3)])?.go).toBe('Erase and start new');
  });

  it('erases a capture with no photos without asking', () => {
    const counted = (nodesSatisfied: number) => startOffer(
      { ok: true, value: [{ ...project(3, true), nodesTotal: 38, nodesSatisfied }] }, null, 'kept');
    expect(counted(0).question).toBeNull();
    expect(counted(0).resume).toBe(3);
    expect(counted(1).question?.go).toBe('Erase and start new');
  });

  it('asks when the page could not tell whether a capture is stored', () => {
    const status = { code: 'Internal', component: 'ProjectManager', detail: 'refused' } as const;
    for (const offer of [
      startOffer({ ok: false, status }, null, 'kept'),
      startOffer({ ok: true, value: [] }, 'VersionError: the database is newer', 'kept'),
    ]) {
      expect(offer.question?.go).toBe('Erase and start new');
      expect(offer.question?.text).toMatch(/may be a capture/);
    }
  });

  it('says a capture on a tier of the page\'s own will be lost, and that it erases nothing', () => {
    // A second tab, or one opened while the last was still closing (ADR 0063). Nothing stored is in
    // the tier it empties, so what is at stake is the capture about to start.
    const status = { code: 'Internal', component: 'ProjectManager', detail: 'refused' } as const;
    for (const offer of [
      startOffer({ ok: true, value: [] }, null, 'own'),
      startOffer({ ok: true, value: [unreadable(2), elsewhere(3)] }, null, 'own'),
      startOffer({ ok: false, status }, null, 'own'),
    ]) {
      expect(offer.question).toMatchObject({ go: 'Start anyway', stay: 'Not now' });
      expect(offer.question?.text).toMatch(/lost/);
      expect(offer.question?.text).not.toMatch(/erase/i);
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

  it('asks when nothing is being saved, on top of what a new capture erases', () => {
    const asked = askWhileNotSaving(null);
    expect(asked).toMatchObject({ go: 'Start anyway', stay: 'Not now' });
    expect(asked.text).toMatch(/lost/);
    const { question } = startOffer({ ok: true, value: [project(3, true)] }, null, 'kept');
    const both = askWhileNotSaving(question);
    expect(both).toMatchObject({ go: 'Erase and start new', stay: 'Keep it' });
    expect(both.text).toMatch(/lost/);
    expect(both.text).toMatch(/erases the last one/);
  });

  it('does not read a listing that failed as one with nothing to resume', () => {
    // A new capture empties the spill tier, so if a capture is waiting in it the press that the
    // old line invited would erase it. The listing could not say, so the line says that instead
    // of "continue" (ADR 0078).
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
    expect(offer.message).toContain('reload');
    expect(offer.message).not.toBe(NEW_ONLY);
  });
});
