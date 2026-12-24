import { afterEach, beforeEach, expect, it, vi } from 'vitest';
import { createQuestion } from './question';

const QUESTION = { text: 'This cannot be taken back.', go: 'Do it', stay: 'Keep it' };

function rig() {
  document.body.innerHTML = `<div id="instead"><button>Press</button></div>
    <div id="box" hidden><p id="text"></p><button id="stay"></button><button id="go"></button></div>`;
  const el = <T extends HTMLElement = HTMLElement>(id: string) => document.getElementById(id) as T;
  const ui = {
    instead: el('instead'),
    box: el('box'),
    text: el('text'),
    go: el<HTMLButtonElement>('go'),
    stay: el<HTMLButtonElement>('stay'),
  };
  const answers: string[] = [];
  const asking = createQuestion(ui);
  const ask = () =>
    asking.ask(
      QUESTION,
      () => {
        answers.push('go');
      },
      () => {
        answers.push('stay');
      },
    );
  return { ui, asking, ask, answers };
}

let r: ReturnType<typeof rig>;
beforeEach(() => {
  vi.useFakeTimers();
  r = rig();
});
afterEach(() => {
  vi.useRealTimers();
});

it('takes the place of the buttons it was asked from, on the answer that costs nothing', () => {
  r.ask();
  expect([r.ui.instead.hidden, r.ui.box.hidden]).toEqual([true, false]);
  expect([r.ui.text, r.ui.go, r.ui.stay].map((part) => part.textContent)).toEqual([
    QUESTION.text,
    QUESTION.go,
    QUESTION.stay,
  ]);
  expect(document.activeElement).toBe(r.ui.stay);
  r.ui.stay.click();
  expect(r.answers).toEqual(['stay']);
  expect([r.ui.instead.hidden, r.ui.box.hidden]).toEqual([false, true]);
});

it('answers inside the press, which is the only time a browser asks for a permission', () => {
  r.ask();
  vi.advanceTimersByTime(600);
  r.ui.go.click();
  expect(r.answers).toEqual(['go']);
  expect(r.ui.box.hidden).toBe(true);
});

it('is not answered by the second tap of a double one, however soon after the last one it comes', () => {
  r.ask();
  r.ui.go.click();
  expect(r.answers).toEqual([]);
  for (const answered of [true, false]) {
    vi.advanceTimersByTime(300);
    if (answered) r.ui.stay.click();
    r.ask();
    vi.advanceTimersByTime(400);
    expect(r.ui.go.disabled).toBe(true);
    r.ask();
  }
  vi.advanceTimersByTime(600);
  expect(r.ui.go.disabled).toBe(false);
});

it('can be taken away unanswered', () => {
  r.ask();
  r.asking.drop();
  expect([r.ui.instead.hidden, r.ui.box.hidden]).toEqual([false, true]);
  expect(r.answers).toEqual([]);
});
