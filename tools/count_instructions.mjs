/**
 * Makes a WebAssembly module count the instructions it runs, and export the count as `instructions`.
 *
 * Every stretch that is run from end to end or not at all first adds its length to a counter. The same
 * work then gives the same number on any machine, however busy, which no clock does.
 *
 * An instruction that copies or fills memory can move megabytes. It adds one for every byte, which is about
 * what that takes: eight more copies of the picture at each step of a preview made the step take 30% more
 * time and its count 25% higher.
 */

const range = (from, to) => Array.from({ length: to - from + 1 }, (_, i) => from + i);

const [IMPORTS, GLOBALS, EXPORTS, CODE] = [2, 6, 7, 10];
const [BR_TABLE, SELECT_TYPED, F32_CONST, F64_CONST, MISC, SIMD] = [0x0e, 0x1c, 0x43, 0x44, 0xfc, 0xfd];

/** What ends a stretch: control can arrive after it, or leave there. A call comes back, so it is none. */
const ENDS_A_STRETCH = new Set([
  ...range(0x03, 0x05), // loop, if, else
  ...range(0x07, 0x09), // catch, throw, rethrow
  ...range(0x0b, 0x0f), // end, br, br_if, br_table, return
  0x18,
  0x19, // delegate, catch_all
]);

/** How many numbers follow an instruction, for all but those that `skipOperands` takes one by one. */
const OPERANDS = new Map(
  [
    [0, [0x00, 0x01, 0x05, 0x0b, 0x0f, 0x19, 0x1a, 0x1b, ...range(0x45, 0xc4), 0xd1]],
    [
      1,
      [
        0x02,
        0x03,
        0x04,
        0x06,
        0x07,
        0x08,
        0x09,
        0x0c,
        0x0d,
        0x10,
        0x18,
        ...range(0x20, 0x26),
        ...range(0x3f, 0x42),
        0xd0,
        0xd2,
      ],
    ],
    [2, [0x11, ...range(0x28, 0x3e)]],
  ].flatMap(([count, opcodes]) => opcodes.map((opcode) => [opcode, count])),
);

const [COPY, FILL] = [10, 11];
const MISC_OPERANDS = [0, 0, 0, 0, 0, 0, 0, 0, 2, 1, 2, 1, 2, 1, 2, 1, 1, 1];

/** A number as the format writes it: seven bits a byte, the lowest first. */
function unsigned(value) {
  const bytes = [];
  for (let rest = value; ; rest = Math.floor(rest / 128)) {
    if (rest < 128) return [...bytes, rest];
    bytes.push((rest % 128) + 128);
  }
}

/** The same where the format has a sign, which is the highest bit of the last byte. */
function positive(value) {
  const bytes = unsigned(value);
  const last = bytes.pop();
  return last < 64 ? [...bytes, last] : [...bytes, last + 128, 0];
}

class Reader {
  constructor(bytes, at) {
    this.bytes = bytes;
    this.at = at;
  }

  byte() {
    return this.bytes[this.at++];
  }

  number() {
    let value = 0;
    for (let scale = 1; ; scale *= 128) {
      const byte = this.byte();
      value += (byte % 128) * scale;
      if (byte < 128) return value;
    }
  }

  skipNumbers(count) {
    for (let i = 0; i < count; i += 1) while (this.byte() >= 128);
  }

  skipName() {
    const length = this.number();
    this.at += length;
  }

  skipOperands(opcode) {
    if (OPERANDS.has(opcode)) this.skipNumbers(OPERANDS.get(opcode));
    else if (opcode === BR_TABLE) this.skipNumbers(this.number() + 1);
    else if (opcode === SELECT_TYPED) this.skipNumbers(this.number());
    else if (opcode === F32_CONST) this.at += 4;
    else if (opcode === F64_CONST) this.at += 8;
    else if (opcode === MISC) this.skipNumbers(MISC_OPERANDS[this.number()]);
    else if (opcode === SIMD) this.skipSimdOperands(this.number());
    else throw new Error(`an instruction this does not know: 0x${opcode.toString(16)}`);
  }

  skipSimdOperands(opcode) {
    const inMemory = opcode <= 11 || (opcode >= 84 && opcode <= 93);
    if (inMemory) this.skipNumbers(2);
    if (opcode === 12 || opcode === 13) this.at += 16; // a constant, a shuffle
    if ((opcode >= 21 && opcode <= 34) || (opcode >= 84 && opcode <= 91)) this.at += 1; // a lane
  }

  /** How many of the globals are imported, which are numbered before the module's own. */
  importedGlobals() {
    let globals = 0;
    for (let left = this.number(); left > 0; left -= 1) {
      this.skipName();
      this.skipName();
      const kind = this.byte();
      if (kind === 3) {
        // a global: its type, and whether it can change
        this.at += 2;
        globals += 1;
      } else if (kind === 0) {
        // a function: its type
        this.skipNumbers(1);
      } else {
        // a table or a memory, of one limit or two. A tag: a zero and its type.
        if (kind === 1) this.at += 1;
        this.skipNumbers((this.byte() % 2) + 1);
      }
    }
    return globals;
  }
}

/** One function's body, with the counter stepped at the start of each stretch, and before what moves memory. */
function counted(bytes, from, to, counter, moved) {
  const body = new Reader(bytes, from);
  for (let left = body.number(); left > 0; left -= 1) body.skipNumbers(2); // the local variables
  const parts = [bytes.subarray(from, body.at)];
  // How much is moved lies on top of the stack, where it has to be again afterwards.
  const countMoved = Uint8Array.from([
    0x24,
    ...moved,
    0x23,
    ...counter,
    0x23,
    ...moved, // global.set, global.get, global.get
    0xad,
    0x7c,
    0x24,
    ...counter,
    0x23,
    ...moved, // to an i64, i64.add, global.set, global.get
  ]);
  while (body.at < to) {
    let start = body.at;
    const stretch = [];
    let length = 0;
    for (let opcode; body.at < to && !ENDS_A_STRETCH.has(opcode); length += 1) {
      const at = body.at;
      opcode = body.byte();
      body.skipOperands(opcode);
      if (opcode === MISC && [COPY, FILL].includes(bytes[at + 1])) {
        stretch.push(bytes.subarray(start, at), countMoved);
        start = at;
      }
    }
    parts.push(
      // global.get, i64.const, i64.add, global.set
      Uint8Array.from([0x23, ...counter, 0x42, ...positive(length), 0x7c, 0x24, ...counter]),
      ...stretch,
      bytes.subarray(start, body.at),
    );
  }
  return Buffer.concat(parts);
}

/** The module with the counter in it. */
export function countInstructions(bytes) {
  const module = new Reader(bytes, 8);
  const parts = [bytes.subarray(0, 8)];
  const section = (id, count, content) => {
    const body = Buffer.concat([Uint8Array.from(unsigned(count)), ...content]);
    parts.push(Uint8Array.from([id, ...unsigned(body.length)]), body);
  };

  let globals = 0;
  while (module.at < bytes.length) {
    const start = module.at;
    const id = module.byte();
    const size = module.number();
    const end = module.at + size;
    if (id === GLOBALS) {
      const own = module.number();
      globals += own;
      // An i64 and an i32 that can change, and are zero to begin with.
      section(id, own + 2, [
        bytes.subarray(module.at, end),
        Uint8Array.from([0x7e, 1, 0x42, 0, 0x0b, 0x7f, 1, 0x41, 0, 0x0b]),
      ]);
    } else if (id === EXPORTS) {
      const own = module.number();
      const name = Buffer.from('instructions');
      section(id, own + 1, [
        bytes.subarray(module.at, end),
        Uint8Array.from([name.length, ...name, 3, ...unsigned(globals)]),
      ]);
    } else if (id === CODE) {
      const functions = module.number();
      const bodies = [];
      for (let i = 0; i < functions; i += 1) {
        const length = module.number();
        const body = counted(bytes, module.at, module.at + length, unsigned(globals), unsigned(globals + 1));
        bodies.push(Uint8Array.from(unsigned(body.length)), body);
        module.at += length;
      }
      section(id, functions, bodies);
    } else {
      if (id === IMPORTS) globals = module.importedGlobals();
      parts.push(bytes.subarray(start, end));
    }
    module.at = end;
  }
  return Buffer.concat(parts);
}
