/**
 * A question asked in the page before something that cannot be taken back, in place of the buttons it
 * was asked from.
 */
export interface Question {
  text: string;
  go: string;
  stay: string;
}

export interface QuestionElements {
  /** What the question takes the place of. */
  instead: HTMLElement;
  box: HTMLElement;
  text: HTMLElement;
  go: HTMLButtonElement;
  stay: HTMLButtonElement;
}

/** The buttons change places under the finger, and the second tap of a double one must not answer. */
const ANSWER_WAIT_MS = 600;

export interface Asking {
  /** Asks, in place of whatever was asked before. Each answer runs inside the press that gives it. */
  ask(question: Question, go: () => void, stay: () => void): void;
  /** Takes the question away unanswered. */
  drop(): void;
}

export function createQuestion(ui: QuestionElements): Asking {
  let timer: ReturnType<typeof setTimeout> | undefined;
  const drop = () => {
    clearTimeout(timer);
    ui.box.hidden = true;
    ui.instead.hidden = false;
  };
  return {
    ask(question, go, stay) {
      ui.text.textContent = question.text;
      ui.go.textContent = question.go;
      ui.stay.textContent = question.stay;
      ui.go.onclick = () => {
        drop();
        go();
      };
      ui.stay.onclick = () => {
        drop();
        stay();
      };
      ui.instead.hidden = true;
      ui.box.hidden = false;
      ui.stay.focus();
      ui.go.disabled = true;
      clearTimeout(timer);
      timer = setTimeout(() => {
        ui.go.disabled = false;
      }, ANSWER_WAIT_MS);
    },
    drop,
  };
}
