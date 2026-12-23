/**
 * A promise of the browser's that may never settle, given `ms` to do so.
 *
 * `late` gets what comes after that, because nobody else will: a file or a database that opens then is
 * still open.
 */
export function within<T>(
  ms: number,
  what: string,
  promise: Promise<T>,
  late: (value: T) => void = () => {},
): Promise<T> {
  return new Promise((resolve, reject) => {
    let over = false;
    const timer = setTimeout(() => {
      over = true;
      reject(new Error(`${what} did not answer in ${ms / 1000} seconds`));
    }, ms);
    promise.then(
      (value) => {
        clearTimeout(timer);
        if (over) late(value);
        else resolve(value);
      },
      (cause: unknown) => {
        clearTimeout(timer);
        reject(cause);
      },
    );
  });
}
