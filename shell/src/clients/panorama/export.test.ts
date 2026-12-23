// The button that hands the panorama over: what a press asks for, and what is said of what became of it.
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import type { BuildId, Status } from '../../../../contracts/ts/contracts';
import { createExporter, sphereFileName, type WrittenFile } from './export';
import type { Answered } from './refusals';

beforeEach(() => {
  vi.useFakeTimers();
});
afterEach(() => {
  vi.useRealTimers();
  vi.restoreAllMocks();
});

type Outcome = Awaited<ReturnType<WrittenFile['handOver']>>;

const ABOUT = 'The sphere as one picture.';
const FIRST = 1 as BuildId;
const SECOND = 2 as BuildId;

/** A promise that the test answers. */
function awaited<T>() {
  let answer!: (value: T) => void;
  let fail!: (reason: unknown) => void;
  const promise = new Promise<T>((resolve, reject) => {
    answer = resolve;
    fail = reject;
  });
  return { promise, answer, fail };
}

function setUp(shares = true) {
  const ui = {
    box: document.createElement('div'),
    button: document.createElement('button'),
    note: document.createElement('p'),
  };
  ui.note.textContent = ABOUT;
  const handOver = vi.fn<() => Promise<Outcome>>(async () => 'saved');
  const file: WrittenFile = { name: 'sphere.jpg', handOver };
  const write = vi.fn<(build: BuildId) => Promise<Answered<WrittenFile>>>(async () => ({
    ok: true,
    value: file,
  }));
  const exporter = createExporter(ui, write, shares);
  const settle = () => vi.advanceTimersByTimeAsync(0);
  const press = async () => {
    ui.button.click();
    await settle();
  };
  return { ui, write, handOver, file, exporter, press, settle, note: () => ui.note.textContent };
}

describe('handing the panorama over', () => {
  it('is on screen for a build that has one, under what the phone does with a file', () => {
    for (const [shares, label] of [
      [true, 'Share'],
      [false, 'Save'],
    ] as const) {
      const { ui, exporter } = setUp(shares);
      expect(ui.box.hidden).toBe(true);
      exporter.offer(FIRST);
      expect(ui.box.hidden).toBe(false);
      expect(ui.button.textContent).toBe(label);
      exporter.withdraw();
      expect(ui.box.hidden).toBe(true);
    }
  });

  it.each<[Outcome, string]>([
    ['shared', 'Shared.'],
    ['saved', 'Saving sphere.jpg to your downloads.'],
    // Whoever closed the sheet knows that they did.
    ['cancelled', ABOUT],
    ['late', 'The file is ready. Press Share again.'],
  ])('after %s says "%s", and can be pressed again', async (outcome, said) => {
    const { ui, exporter, handOver, press, note, write } = setUp();
    exporter.offer(FIRST);
    handOver.mockResolvedValueOnce(outcome);
    await press();
    expect(write).toHaveBeenCalledWith(FIRST);
    expect(note()).toBe(said);
    expect(ui.button.disabled).toBe(false);
  });

  it('writes the file once, and gives it to the next press at once', async () => {
    // Inside that press: a browser that wanted a newer one is counting from it.
    const { ui, exporter, handOver, press, write } = setUp();
    exporter.offer(FIRST);
    await press();
    ui.button.click();
    expect(handOver).toHaveBeenCalledTimes(2);
    expect(write).toHaveBeenCalledTimes(1);
  });

  it('takes no second press while the file is made, and one after a while if a sheet says nothing', async () => {
    const { ui, exporter, handOver, press, write, note } = setUp();
    const written = awaited<Answered<WrittenFile>>();
    write.mockReturnValueOnce(written.promise);
    exporter.offer(FIRST);
    await press();
    expect(note()).toBe('Making the file.');
    await vi.advanceTimersByTimeAsync(60_000);
    expect(ui.button.disabled).toBe(true);

    const first = awaited<Outcome>();
    handOver.mockReturnValueOnce(first.promise);
    written.answer({ ok: true, value: { name: 'sphere.jpg', handOver } });
    await vi.advanceTimersByTimeAsync(0);
    expect(ui.button.disabled).toBe(true);
    await vi.advanceTimersByTimeAsync(5000);
    expect(ui.button.disabled).toBe(false);
    await press();
    expect(handOver).toHaveBeenCalledTimes(2);
    expect(note()).toBe('Saving sphere.jpg to your downloads.');
    // And what the first one says after all is old news.
    first.answer('cancelled');
    await vi.advanceTimersByTimeAsync(0);
    expect(note()).toBe('Saving sphere.jpg to your downloads.');
  });

  it('says what to do where the panorama is gone, and asks again on the next press', async () => {
    const said = vi.spyOn(console, 'error').mockImplementation(() => {});
    const { ui, exporter, write, handOver, press, note } = setUp();
    write.mockResolvedValueOnce({
      ok: false,
      status: { code: 'NotFound', component: 'PanoramaBuildManager', detail: 'no such build' } as Status,
    });
    exporter.offer(FIRST);
    await press();
    expect(note()).toBe('The file was not made. This build is not in the app any more. Build again.');
    expect(JSON.stringify(said.mock.calls)).toContain('no such build');
    expect(handOver).not.toHaveBeenCalled();
    expect(ui.button.disabled).toBe(false);
    await press();
    expect(write).toHaveBeenCalledTimes(2);
    expect(handOver).toHaveBeenCalledTimes(1);
  });

  it('says so where the core never answers', async () => {
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const { ui, exporter, write, press, note } = setUp();
    write.mockRejectedValueOnce(new Error('the worker went away'));
    exporter.offer(FIRST);
    await press();
    expect(note()).toBe('The file was not made. The app stopped answering. Reload the page.');
    expect(ui.button.disabled).toBe(false);
  });

  it('hands over nothing of a build that another one has replaced', async () => {
    const { ui, exporter, write, handOver, press, settle, note } = setUp();
    const old = awaited<Answered<WrittenFile>>();
    write.mockReturnValueOnce(old.promise);
    exporter.offer(FIRST);
    await press();
    exporter.withdraw();
    exporter.offer(SECOND);
    expect(ui.button.disabled).toBe(false);
    expect(note()).toBe(ABOUT);
    old.answer({ ok: true, value: { name: 'old.jpg', handOver } });
    await settle();
    expect(handOver).not.toHaveBeenCalled();
    expect(note()).toBe(ABOUT);
    await press();
    expect(write).toHaveBeenLastCalledWith(SECOND);
  });
});

describe('what the file is called', () => {
  it("says what it is and when it was taken, by the phone's own clock", () => {
    expect(sphereFileName(new Date(2026, 11, 3, 9, 5))).toBe('sphere-2026-12-03-0905.jpg');
    expect(sphereFileName(null)).toBe('sphere.jpg');
  });
});
