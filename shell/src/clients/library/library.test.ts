import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import type { ProjectId, ProjectSummary } from '../../../../contracts/ts/contracts';
import { createLibrary, describeCapture, type LibraryPorts } from './library';

function capture(id: number, over: Partial<ProjectSummary> = {}): ProjectSummary {
  return {
    id: id as ProjectId,
    title: `sphere ${id}`,
    nodesTotal: 38,
    nodesSatisfied: 12,
    hasSession: true,
    photosMissing: false,
    sessionUnreadable: false,
    ...over,
  };
}

describe('what is said of a capture', () => {
  it('is how much of it is done, and whether it can go on', () => {
    expect(describeCapture(capture(1), false)).toEqual({ line: '12 of 38 cells done', canOpen: true });
    expect(describeCapture(capture(1, { nodesSatisfied: 38 }), false)).toEqual({
      line: 'complete, 38 cells',
      canOpen: true,
    });
    // Zero is a listing that could not count, and not a sphere without cells.
    expect(describeCapture(capture(1, { nodesTotal: 0, nodesSatisfied: 0 }), false)).toEqual({
      line: 'started',
      canOpen: true,
    });
  });

  it('is why it cannot be opened, where it cannot', () => {
    const cases: [Partial<ProjectSummary>, RegExp][] = [
      [{ hasSession: false }, /nothing captured/],
      [{ sessionUnreadable: true, nodesTotal: 0 }, /another version of this app/],
      [{ photosMissing: true }, /photos.*not on this phone/],
    ];
    for (const [over, why] of cases) {
      const said = describeCapture(capture(1, over), false);
      expect(said.canOpen).toBe(false);
      expect(said.line).toMatch(why);
    }
  });

  it('is that it is open, for the one that is', () => {
    expect(describeCapture(capture(1), true)).toEqual({
      line: 'open now, 12 of 38 cells done',
      canOpen: false,
    });
  });
});

function rig(more: Partial<LibraryPorts> = {}) {
  document.body.innerHTML =
    '<section id="s" hidden><h2 id="h" tabindex="-1"></h2><ul id="l"></ul></section>' +
    '<button id="e"></button>';
  const el = (id: string) => document.getElementById(id) as HTMLElement;
  const ui = { section: el('s'), heading: el('h'), list: el('l') };
  const did: string[] = [];
  const world = { remove: async () => {}, from: null as HTMLElement | null };
  const elsewhere = el('e');
  const library = createLibrary(ui, {
    open: (project, from) => {
      did.push(`open ${project}`);
      world.from = from;
    },
    remove: (project) => {
      did.push(`delete ${project}`);
      return world.remove();
    },
    leaveFocus: () => elsewhere.focus(),
    ...more,
  });
  const rows = () => [...ui.list.children] as HTMLElement[];
  const button = (row: number, name: string) => {
    const found = [...rows()[row].querySelectorAll('button')].find(
      (one) => one.textContent === name && one.closest('[hidden]') === null,
    );
    if (found === undefined) throw new Error(`no ${name} in row ${row}`);
    return found;
  };
  /** What could be pressed in a row now. */
  const offered = (row: number) =>
    [...rows()[row].querySelectorAll('button')]
      .filter((one) => !one.disabled && one.closest('[hidden]') === null)
      .map((one) => one.textContent);
  return { ui, did, world, library, rows, button, offered, elsewhere };
}

let r: ReturnType<typeof rig>;
beforeEach(() => {
  vi.useFakeTimers();
  r = rig();
});
afterEach(() => {
  vi.useRealTimers();
});

describe('the list of captures', () => {
  it('is not there until there is one', () => {
    r.library.show([], null);
    expect(r.ui.section.hidden).toBe(true);
    r.library.show([capture(1)], null);
    expect(r.ui.section.hidden).toBe(false);
    r.library.show([], null);
    expect(r.ui.section.hidden).toBe(true);
  });

  it('has the newest first, whatever order the store lists them in', () => {
    r.library.show([capture(2), capture(7), capture(5)], null);
    expect(r.rows().map((row) => row.querySelector('.capture-title')?.textContent)).toEqual([
      'sphere 7',
      'sphere 5',
      'sphere 2',
    ]);
  });

  it('opens a capture inside the press, which the browser asks for the camera in', () => {
    r.library.show([capture(2), capture(7)], null);
    r.button(1, 'Open').click();
    expect(r.did).toEqual(['open 2']);
    expect(r.world.from).toBe(r.button(1, 'Open'));
  });

  it('offers to open only what can be, and to delete anything', () => {
    r.library.show([capture(3), capture(2, { sessionUnreadable: true }), capture(1)], 3 as ProjectId);
    expect([0, 1, 2].map(r.offered)).toEqual([['Delete'], ['Delete'], ['Open', 'Delete']]);
  });

  it('offers a recording only on a page asked to, and not of a capture whose files change', () => {
    r.library.show([capture(3), capture(2)], 3 as ProjectId);
    expect([0, 1].flatMap(r.offered)).not.toContain('Save this session');
    r = rig({
      record: (project) => {
        r.did.push(`record ${project}`);
      },
    });
    r.library.show([capture(3), capture(2)], 3 as ProjectId);
    expect([0, 1].map(r.offered)).toEqual([['Delete'], ['Open', 'Delete', 'Save this session']]);
    r.button(1, 'Save this session').click();
    expect(r.did).toEqual(['record 2']);
  });

  it('says which capture a button is for to somebody who cannot see the row', () => {
    r.library.show([capture(2)], null);
    expect(r.button(0, 'Delete').getAttribute('aria-describedby')).toBe(
      r.rows()[0].querySelector('.capture-title')?.id,
    );
  });

  it('keeps the focus and an open question while it is read again', () => {
    r.library.show([capture(2), capture(1)], null);
    r.button(1, 'Delete').click();
    const stay = document.activeElement;
    // An element that is moved loses the focus, which this DOM does not show.
    const moved = vi.spyOn(r.ui.list, 'insertBefore');
    r.library.show([capture(3), capture(2), capture(1, { nodesSatisfied: 13 })], null);
    expect(moved).toHaveBeenCalledTimes(1);
    expect(document.activeElement).toBe(stay);
    expect(r.offered(2)).toEqual(['Keep it']);
    expect(r.rows()[2].textContent).toContain('13 of 38');
  });
});

describe('while something else is starting', () => {
  it('opens nothing, also from a row that has just come up', () => {
    r.library.show([capture(1)], null);
    r.library.hold(true);
    r.library.show([capture(2), capture(1)], null);
    expect([0, 1].map(r.offered)).toEqual([['Delete'], ['Delete']]);
    r.library.hold(false);
    expect([0, 1].map(r.offered)).toEqual([
      ['Open', 'Delete'],
      ['Open', 'Delete'],
    ]);
  });

  it('does not give back a button that waits for its own capture to be deleted', async () => {
    let done = () => {};
    r.world.remove = () =>
      new Promise((resolve) => {
        done = resolve;
      });
    r.library.show([capture(1)], null);
    r.button(0, 'Delete').click();
    vi.advanceTimersByTime(600);
    r.button(0, 'Delete').click();
    r.library.hold(true);
    r.library.hold(false);
    expect(r.offered(0)).toEqual([]);
    r.library.hold(true);
    done();
    await vi.advanceTimersByTimeAsync(0);
    expect(r.offered(0)).toEqual(['Delete']);
    r.library.hold(false);
    expect(r.offered(0)).toEqual(['Open', 'Delete']);
  });
});

describe('deleting a capture', () => {
  it('is asked first, and does nothing where the answer is no', () => {
    r.library.show([capture(1)], null);
    r.button(0, 'Delete').click();
    expect(r.rows()[0].textContent).toMatch(/its photos.*no other copy/i);
    expect(r.did).toEqual([]);
    r.button(0, 'Keep it').click();
    expect(r.did).toEqual([]);
    expect(document.activeElement).toBe(r.button(0, 'Delete'));
  });

  it('is done once, and leaves the focus in the list', async () => {
    let done = () => {};
    r.world.remove = () =>
      new Promise((resolve) => {
        done = resolve;
      });
    r.library.show([capture(2), capture(1)], null);
    r.button(0, 'Delete').click();
    vi.advanceTimersByTime(600);
    r.button(0, 'Delete').click();
    expect(r.did).toEqual(['delete 2']);
    // Nothing else can be pressed on it meanwhile, and another capture is not held up.
    expect(r.offered(0)).toEqual([]);
    expect(r.offered(1)).toEqual(['Open', 'Delete']);
    r.library.show([capture(1)], null);
    done();
    await vi.advanceTimersByTimeAsync(0);
    expect(r.rows()).toHaveLength(1);
    expect(document.activeElement).toBe(r.ui.heading);
  });

  it('leaves the focus on what else there is, where it was the last one', async () => {
    r.library.show([capture(1)], null);
    r.button(0, 'Delete').click();
    vi.advanceTimersByTime(600);
    r.button(0, 'Delete').click();
    r.library.show([], null);
    await vi.advanceTimersByTimeAsync(0);
    expect(document.activeElement).toBe(r.elsewhere);
  });

  it('can be asked for again when it was refused', async () => {
    r.library.show([capture(1)], null);
    r.button(0, 'Delete').click();
    vi.advanceTimersByTime(600);
    r.button(0, 'Delete').click();
    await vi.advanceTimersByTimeAsync(0);
    expect(r.offered(0)).toEqual(['Open', 'Delete']);
    expect(document.activeElement).toBe(r.button(0, 'Delete'));
  });
});
