/**
 * Whether there is a capture to come back to, and what to say when there was and it refused.
 *
 * The page must not find this out by trying. `ICaptureSessionManager::Resume` reads its document
 * before it touches anything, so a failed probe is cheap — but a *successful* one opens the
 * camera and starts tracking, which is a resume nobody asked for. So the question is answered
 * from `ProjectManager::List`, which reports it as a fact about the project and hands back no
 * session (ADR 0036).
 *
 * The functions here are decisions rather than rendering, which is why they are testable
 * separately from the page that calls them.
 */
import type { ProjectId, ProjectSummary, Result, Status } from '../../../../contracts/ts/contracts';
import { describeFailure } from './status';

/**
 * The capture worth offering back, or null when there is none.
 *
 * The newest one that has a session, and "newest" is the largest identity: the store issues ids
 * from the clock and above every id it holds, so they ascend with creation, though across tabs
 * only by the second (ADR 0081), while the listing's *order* is whatever the document host's key
 * map happened to iterate.
 *
 * Newest rather than any, because only one capture's frames are in the spill tier: `Begin`
 * empties it, so an older session's document would come back naming frames the tier no longer
 * has (ADR 0034). One unfinished sphere is also the case this is for — resuming means standing in
 * the same spot again, which is a phone call, not tomorrow.
 *
 * And the newest in *this page's* tier. A tab beside the one holding the resident tier captures
 * into one of its own (ADR 0063), so its capture can be newer and still be one this page cannot
 * give back; offered, it was refused, and offered again on every load, in front of the capture
 * this tier does hold (ADR 0083).
 *
 * A capture this build cannot read comes last, offered only where no readable one in this tier is:
 * its refusal withdraws the offer and leaves a new capture, which would empty the tier a readable
 * one is in.
 */
export function resumableProject(projects: readonly ProjectSummary[]): ProjectId | null {
  let newest: ProjectSummary | null = null;
  let newestUnreadable: ProjectSummary | null = null;
  for (const project of projects) {
    if (!project.hasSession || project.sessionInAnotherTier) continue;
    if (project.sessionUnreadable) {
      if (newestUnreadable === null || (project.id as number) > (newestUnreadable.id as number)) {
        newestUnreadable = project;
      }
    } else if (newest === null || (project.id as number) > (newest.id as number)) {
      newest = project;
    }
  }
  return (newest ?? newestUnreadable)?.id ?? null;
}

/**
 * What a refused resume leaves behind. The sentence and the buttons come from one place, so that a
 * line saying "try again" never stands beside a button that is gone.
 */
export interface ResumeRefusal {
  /** What went wrong, and what there is to do about it. */
  message: string;
  /** Whether another press could succeed. */
  offerAgain: boolean;
  /** Whether a new capture could start, which only a device that cannot capture at all rules out. */
  offerFresh: boolean;
}

/**
 * A refused resume, in words. Withdrawn for this page only, and never written down: a newer version of
 * the app reads the capture that this one could not, and has to offer it (ADR 0039).
 */
export function describeResumeRefusal(status: Status): ResumeRefusal {
  const refusal = (why: string, offerAgain: boolean, offerFresh = true): ResumeRefusal =>
    ({ message: `Could not resume that capture. ${why}`, offerAgain, offerFresh });
  switch (status.code) {
    case 'Unsupported':
      return refusal('It was made by another version of this app, and this one cannot read it. It is '
        + 'kept for one that can.', false);
    case 'NotFound':
      return refusal('It is not on this phone any more.', false);
    case 'FailedPrecondition':
      return refusal('Its photos cannot be reached from this page. Close any other tab of this app, '
        + 'then try again.', true);
    case 'Busy':
      return refusal('It is open in another tab of this app. Close that tab, then try again.', true);
    case 'SensorUnavailable':
      return refusal(`${describeFailure(status)} The capture is kept.`, false, false);
    default:
      return refusal(`${describeFailure(status)} The capture is kept: try again, or start a new one.`,
                     true);
  }
}

/**
 * Where this page's photos go: the file a reload resumes from, one of the page's own that no later
 * page reads (ADR 0063), or nowhere but memory. The last two both lose a capture when the page
 * closes, and only the first of them is about another tab.
 */
export type PhotoStorage = 'kept' | 'own' | 'none';

export function photoStorage(
  tier: { canSpill(): boolean; holdsResidentTier(): boolean },
): PhotoStorage {
  if (!tier.canSpill()) return 'none';
  return tier.holdsResidentTier() ? 'kept' : 'own';
}

/** What starting a new capture would cost, and the two answers, asked in the page beforehand. */
export interface StartQuestion {
  text: string;
  go: string;
  stay: string;
}

/**
 * The question a new capture has to be asked, or null where it costs nothing.
 *
 * A new capture empties the tier it writes to (ADR 0034). On a tier of the page's own that erases
 * nothing stored, and what is lost instead is the new capture, since no later page reads that tier
 * (ADR 0063).
 */
function questionBeforeNew(stored: 'none' | 'one' | 'unknown',
                           photos: PhotoStorage): StartQuestion | null {
  if (photos !== 'kept') {
    return {
      text: photos === 'own'
        ? 'Close any other tab of this app and reload first, or this capture will be lost when '
          + 'the page closes.'
        : 'This browser gives the app no place to keep photos, so this capture will be lost when '
          + 'the page closes. A private window can be the reason.',
      go: 'Start anyway',
      stay: 'Not now',
    };
  }
  if (stored === 'none') return null;
  return {
    text: stored === 'one'
      ? 'Starting a new capture erases the last one and its photos. There is no other copy.'
      : 'There may be a capture stored on this phone. Starting a new one erases it.',
    go: 'Erase and start new',
    stay: 'Keep it',
  };
}

/**
 * The question while nothing is being saved, on top of what a new capture costs anyway: whoever erases
 * the last one now has neither.
 */
export function askWhileNotSaving(question: StartQuestion | null): StartQuestion {
  const lost = 'Nothing is being saved on this page, so a new capture will be lost when it closes. '
    + 'Reload first.';
  return question === null
    ? { text: lost, go: 'Start anyway', stay: 'Not now' }
    : { ...question, text: `${lost} ${question.text}` };
}

const RESUME_OR_NEW = 'Resume the last capture, or start a new one.';

/**
 * What the page offers once the core is up: the capture to resume, if any, and the line saying
 * which presses are on offer.
 *
 * A listing that failed is not one with nothing in it. A new capture empties the spill tier
 * (ADR 0034), so a line inviting one after a listing that could not say whether a capture is
 * waiting invites the press that would erase it. The new capture stays on offer, since a store
 * that keeps failing must not lock the user out of capturing anything, and the line says what it
 * would cost (ADR 0078).
 *
 * `photos` is `'own'` for a page whose worker took a tier of its own rather than the resident one: a
 * second tab, or one opened while the last tab's worker was still letting go (ADR 0063). There a
 * capture in another tier may be the resident tier's, still on disk and offered by a reload that
 * gets the resident tier, so the line says one may be waiting. "May", because the page cannot tell
 * it from one the resident tier will not give back: an older capture it has since cleared, another
 * fallback tier's, one that named frames on a page with no tier, or one with no frames written on
 * a page with no tier, which only such a page offers. Where nothing readable is offered, that is,
 * since an unreadable capture can be offered on any tier. On the resident tier every capture in
 * another tier is one of those, and nothing is said (ADR 0083).
 */
export function startOffer(listed: Result<ProjectSummary[]>, storageError: string | null,
                           photos: PhotoStorage): {
  resume: ProjectId | null;
  message: string;
  question: StartQuestion | null;
} {
  // A store that would not load lists nothing and fails nothing: the worker's host starts empty and
  // keeps the app running, so an empty listing is all the core can report. Said as a failed
  // listing is, since a capture may be waiting on disk all the same.
  if (storageError !== null) {
    return {
      resume: null,
      question: questionBeforeNew('unknown', photos),
      message:
        'The app could not tell whether a capture is waiting: the saved projects did ' +
        `not load (${storageError}) — reload to try again; a new capture would clear one ` +
        'that is, and would not be saved',
    };
  }
  if (!listed.ok) {
    return {
      resume: null,
      question: questionBeforeNew('unknown', photos),
      message:
        'The app could not tell whether a capture is waiting. ' +
        `${describeFailure(listed.status)} Reload to try again: a new capture would clear one ` +
        'that is.',
    };
  }
  const resume = resumableProject(listed.value);
  const offered = listed.value.find((project) => project.id === resume);
  // A listing that counts no cells at all has not counted the photos either, so that one is asked.
  const holdsNone = offered !== undefined && offered.nodesTotal > 0 && offered.nodesSatisfied === 0;
  const question = questionBeforeNew(offered === undefined || holdsNone ? 'none' : 'one', photos);
  const readableOffered = offered !== undefined && !offered.sessionUnreadable;
  if (!readableOffered && photos === 'own'
      && listed.value.some((project) => project.hasSession && project.sessionInAnotherTier)) {
    // An unreadable capture is still offered, and the line names that press first, apart from the
    // hint, so the hint does not read as what the resume button reaches.
    return {
      resume,
      question,
      message: resume === null
        ? 'A capture may be waiting that this page could not open. Close any other tab of this ' +
          'app and reload to find out, or start a new one.'
        : `${RESUME_OR_NEW} A capture that this page could not open may also be waiting. Close ` +
          'any other tab of this app and reload to find out.',
    };
  }
  return {
    resume,
    question,
    message: resume === null
      ? 'Start a new capture. Your phone may ask to use its camera and motion sensors.'
      : RESUME_OR_NEW,
  };
}
