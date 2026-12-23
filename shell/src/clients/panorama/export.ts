/**
 * The button that hands over the panorama on the screen as a file: shared where the phone shares files, and
 * saved where it does not (ADR 0087).
 */
import type { BuildId } from '../../../../contracts/ts/contracts';
import { READING, refused, unanswered, type Answered } from './refusals';

export interface ExportElements {
  /** The button and its note, on screen while there is something to hand over. */
  box: HTMLElement;
  button: HTMLButtonElement;
  /** Says what the file is, and then what became of it. */
  note: HTMLElement;
}

export interface WrittenFile {
  readonly name: string;
  /** Asks the browser to take it. `late` is a browser that wants a newer press than the one it was given. */
  handOver(): Promise<'shared' | 'saved' | 'cancelled' | 'late'>;
}

export interface Exporter {
  /** Puts up the button for the panorama of this build. */
  offer(build: BuildId): void;
  /** Takes it down again. Nothing is said any more about a press from before. */
  withdraw(): void;
}

/** How long a share sheet has the button to itself. Not every browser says that one was closed. */
const SHEET_MS = 3000;

/** What the file of a sphere is called: what it is, and when its capture began. */
export function sphereFileName(taken: Date | null): string {
  if (taken === null) return 'sphere.jpg';
  const two = (value: number) => String(value).padStart(2, '0');
  const day = [taken.getFullYear(), two(taken.getMonth() + 1), two(taken.getDate())].join('-');
  return `sphere-${day}-${two(taken.getHours())}${two(taken.getMinutes())}.jpg`;
}

/** `write` has the core write the panorama of a build, and answers when the page has the file. */
export function createExporter(
  ui: ExportElements,
  write: (build: BuildId) => Promise<Answered<WrittenFile>>,
  shares: boolean,
): Exporter {
  const label = shares ? 'Share' : 'Save';
  const about = ui.note.textContent;
  ui.button.textContent = label;
  /** Kept after the first press, so that the next one does not wait for it. */
  let file: WrittenFile | null = null;
  // Which press or offer was the last. One before it has nothing more to say.
  let turn = 0;

  const became = {
    shared: () => 'Shared.',
    saved: (name: string) => `Saving ${name} to your downloads.`,
    cancelled: () => about,
    late: () => `The file is ready. Press ${label} again.`,
  };

  async function press(build: BuildId): Promise<void> {
    const mine = ++turn;
    ui.button.disabled = true;
    try {
      if (file === null) {
        ui.note.textContent = 'Making the file.';
        const written = await write(build);
        if (mine !== turn) return;
        if (!written.ok) {
          ui.note.textContent = refused('The file was not made.', written.status, READING);
          return;
        }
        file = written.value;
        ui.note.textContent = about;
      }
      setTimeout(() => {
        if (mine === turn) ui.button.disabled = false;
      }, SHEET_MS);
      const { name } = file;
      const outcome = await file.handOver();
      if (mine === turn) ui.note.textContent = became[outcome](name);
    } catch (reason: unknown) {
      if (mine === turn) ui.note.textContent = unanswered('The file was not made.', reason);
    } finally {
      if (mine === turn) ui.button.disabled = false;
    }
  }

  const put = (build: BuildId | null) => {
    turn += 1;
    file = null;
    ui.box.hidden = build === null;
    ui.button.disabled = false;
    ui.button.onclick =
      build === null
        ? null
        : () => {
            void press(build);
          };
    ui.note.textContent = about;
  };
  put(null);
  return { offer: put, withdraw: () => put(null) };
}
