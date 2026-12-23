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
import type { Question } from '../question';
import { describeFailure, OPEN_IN_ANOTHER_TAB } from './status';

/**
 * The capture worth offering back, or null when there is none: the newest one, because resuming means
 * standing in the same spot again. Ids ascend with creation (ADR 0081), and the listing is in no order.
 *
 * One that this build cannot read, or whose photos are not here, would only be refused. The list of
 * captures says so beside it (ADR 0104).
 */
export function resumableProject(projects: readonly ProjectSummary[]): ProjectId | null {
  let newest: ProjectSummary | null = null;
  for (const project of projects) {
    if (!project.hasSession || project.sessionInAnotherTier || project.sessionUnreadable) continue;
    if (newest === null || (project.id as number) > (newest.id as number)) newest = project;
  }
  return newest?.id ?? null;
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
      return refusal('Its photos are not on this phone any more.', false);
    case 'Busy':
      return refusal(OPEN_IN_ANOTHER_TAB, true);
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

/** The question a new capture has to be asked, or null where its photos are kept (ADR 0104). */
function questionBeforeNew(photos: PhotoStorage): Question | null {
  if (photos === 'kept') return null;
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

/** The question while nothing is being saved, on top of what there is to ask anyway. */
export function askWhileNotSaving(question: Question | null): Question {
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
 * A listing that failed is not one with nothing in it, and the line says so (ADR 0078).
 *
 * `photos` is `'own'` for a page whose worker took a tier of its own rather than the resident one: a
 * second tab, or one opened while the last tab's worker was still letting go (ADR 0063). There a
 * capture in another tier may be the resident tier's, still on disk and offered by a reload that
 * gets the resident tier, so the line says one may be waiting. "May", because the page cannot tell
 * it from one the resident tier will not give back: an older capture it has since cleared, another
 * fallback tier's, one that named frames on a page with no tier, or one with no frames written on
 * a page with no tier, which only such a page offers. On the resident tier every capture in
 * another tier is one of those, and nothing is said (ADR 0083).
 */
export function startOffer(listed: Result<ProjectSummary[]>, storageError: string | null,
                           photos: PhotoStorage): {
  resume: ProjectId | null;
  message: string;
  question: Question | null;
} {
  const question = questionBeforeNew(photos);
  // A store that would not load lists nothing and fails nothing: the worker's host starts empty and
  // keeps the app running, so an empty listing is all the core can report. Said as a failed
  // listing is, since a capture may be waiting on disk all the same.
  if (storageError !== null) {
    return {
      resume: null,
      question,
      message:
        'The app could not tell whether a capture is waiting: the saved projects did ' +
        `not load (${storageError}). Reload to try again. A new capture would not be saved.`,
    };
  }
  if (!listed.ok) {
    return {
      resume: null,
      question,
      message:
        'The app could not tell whether a capture is waiting. ' +
        `${describeFailure(listed.status)} Reload to try again.`,
    };
  }
  const resume = resumableProject(listed.value);
  if (resume === null && photos === 'own'
      && listed.value.some((project) => project.hasSession && project.sessionInAnotherTier)) {
    return {
      resume,
      question,
      message: 'A capture may be waiting that this page could not open. Close any other tab of this ' +
        'app and reload to find out, or start a new one.',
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
