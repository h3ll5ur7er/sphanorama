/**
 * A write to the page that is left out while the value is the one it wrote last. Guidance is drawn from
 * every reading, and the browser does not compare: it lays the page out again for a value that is
 * already there. Only for what nobody else writes to.
 */
export function whenNew<T extends string | boolean>(write: (value: T) => void): (value: T) => void {
  let last: T | undefined;
  return (value) => {
    if (value === last) return;
    last = value;
    write(value);
  };
}
