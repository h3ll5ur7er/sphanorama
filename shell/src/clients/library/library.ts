/**
 * The captures on this phone: how far each one is, and the two things to do with one, open it and
 * delete it.
 */
import type { ProjectId, ProjectSummary } from '../../../../contracts/ts/contracts';
import { createQuestion, type Question } from '../question';

export interface LibraryElements {
  /** Out of sight while there is no capture, so that the first start has one button. */
  section: HTMLElement;
  /** Can take the focus that a deleted row leaves behind. */
  heading: HTMLElement;
  list: HTMLElement;
}

export interface LibraryPorts {
  /**
   * Goes on with a capture. Called inside the press, which is when a browser asks for the camera. `from` is
   * the button, for the focus to come back to.
   */
  open(project: ProjectId, from: HTMLElement): void;
  /** Deletes a capture and shows the list again, or says why not. Never rejects. */
  remove(project: ProjectId): Promise<void>;
  /** Puts the focus on what the page offers besides the list, which is gone with its last capture. */
  leaveFocus(): void;
  /** Saves a capture's photos and session as a file. Only for a page that was asked to offer it. */
  record?(project: ProjectId): void;
}

export interface Library {
  /** Draws these captures, in place of the ones before. `open` is the one with a session. */
  show(captures: readonly ProjectSummary[], open: ProjectId | null): void;
  /** While a capture is starting, whoever started it, none can be opened. */
  hold(held: boolean): void;
}

const DELETE: Question = {
  text: 'Delete this capture and its photos? There is no other copy.',
  go: 'Delete',
  stay: 'Keep it',
};

/** How far a capture is, or why it cannot be opened. */
export function describeCapture(
  capture: ProjectSummary,
  isOpen: boolean,
): { line: string; canOpen: boolean } {
  if (!capture.hasSession) return { line: 'nothing captured yet', canOpen: false };
  if (capture.sessionUnreadable) {
    return { line: 'made by another version of this app, and kept for it', canOpen: false };
  }
  if (capture.photosMissing) {
    return { line: 'its photos are not on this phone any more', canOpen: false };
  }
  const { nodesTotal, nodesSatisfied } = capture;
  // A document from before captures kept their cells has none to count.
  const line =
    nodesTotal === 0
      ? 'started'
      : nodesSatisfied >= nodesTotal
        ? `complete, ${nodesTotal} cells`
        : `${nodesSatisfied} of ${nodesTotal} cells done`;
  return { line: isOpen ? `open now, ${line}` : line, canOpen: !isOpen };
}

interface Row {
  item: HTMLElement;
  /** Sets which of its buttons can be pressed now. */
  enable(): void;
  update(capture: ProjectSummary, isOpen: boolean): void;
}

export function createLibrary(ui: LibraryElements, ports: LibraryPorts): Library {
  const rows = new Map<ProjectId, Row>();
  let held = false;

  const make = (project: ProjectId): Row => {
    const add = <K extends keyof HTMLElementTagNameMap>(tag: K, into: HTMLElement, name = '') => {
      const made = document.createElement(tag);
      if (name !== '') made.className = name;
      into.append(made);
      return made;
    };
    const item = document.createElement('li');
    const title = add('p', item, 'capture-title');
    title.id = `capture-${project}`;
    const state = add('p', item, 'capture-state');
    const button = (into: HTMLElement, label: string) => {
      const made = add('button', into);
      made.type = 'button';
      made.textContent = label;
      made.setAttribute('aria-describedby', title.id);
      return made;
    };
    const buttons = add('div', item, 'capture-buttons');
    const open = button(buttons, 'Open');
    const remove = button(buttons, 'Delete');
    const { record } = ports;
    const save = record === undefined ? null : button(item, 'Save this session');
    if (save !== null) {
      save.className = 'capture-record';
      save.onclick = () => record?.(project);
    }
    const box = add('div', item, 'capture-ask');
    box.hidden = true;
    box.setAttribute('role', 'group');
    const text = add('p', box);
    const question = createQuestion({
      instead: buttons,
      box,
      text,
      stay: button(box, DELETE.stay),
      go: button(box, DELETE.go),
    });

    let removing = false;
    const enable = () => {
      open.disabled = held || removing;
      remove.disabled = removing;
    };
    enable();

    open.onclick = () => ports.open(project, open);
    remove.onclick = () =>
      question.ask(
        DELETE,
        () => {
          removing = true;
          enable();
          void ports.remove(project).then(() => {
            removing = false;
            enable();
            if (rows.has(project)) remove.focus();
            else if (rows.size > 0) ui.heading.focus();
            else ports.leaveFocus();
          });
        },
        () => remove.focus(),
      );

    return {
      item,
      enable,
      update(capture, isOpen) {
        const { line, canOpen } = describeCapture(capture, isOpen);
        title.textContent = capture.title;
        state.textContent = line;
        open.hidden = !canOpen;
        // Not while it is open: its files go on changing.
        if (save !== null) save.hidden = !canOpen;
      },
    };
  };

  return {
    show(captures, open) {
      // The store issues ids that ascend with creation (ADR 0081).
      const newestFirst = [...captures].sort((a, b) => (b.id as number) - (a.id as number));
      for (const [project, row] of rows) {
        if (captures.some((capture) => capture.id === project)) continue;
        row.item.remove();
        rows.delete(project);
      }
      newestFirst.forEach((capture, at) => {
        const row = rows.get(capture.id) ?? make(capture.id);
        rows.set(capture.id, row);
        row.update(capture, capture.id === open);
        // Only where it is not there already: an element that is moved loses the focus.
        const there = ui.list.children[at];
        if (there !== row.item) ui.list.insertBefore(row.item, there ?? null);
      });
      ui.section.hidden = captures.length === 0;
    },

    hold(now) {
      held = now;
      for (const row of rows.values()) row.enable();
    },
  };
}
