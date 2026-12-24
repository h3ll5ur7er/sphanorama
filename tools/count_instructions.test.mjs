// The counter against functions small enough to count by hand.
import { describe, expect, it } from 'vitest';

import { countInstructions } from './count_instructions.mjs';

const number = (value) => (value < 128 ? [value] : [(value % 128) + 128, ...number(value >> 7)]);
const section = (id, ...content) => [id, ...number(content.length), ...content];

// A module whose one function takes a number and answers one, is exported as `f`, and has a page of
// memory and a tag to throw. `imports` stands for the imports section.
function moduleOf(body, { imports = [] } = {}) {
  const code = [1, 1, 0x7b, ...body, 0x0b]; // one local variable, of 16 bytes
  return Uint8Array.from([
    0,
    ...Buffer.from('asm'),
    1,
    0,
    0,
    0,
    ...section(1, 2, 0x60, 1, 0x7f, 1, 0x7f, 0x60, 0, 0),
    ...imports,
    ...section(3, 1, 0),
    ...section(5, 1, 0, 1),
    ...section(13, 1, 0, 1),
    ...section(6, 1, 0x7f, 0, 0x41, 7, 0x0b),
    ...section(7, 1, 1, ...Buffer.from('f'), 0, 0),
    ...section(10, 1, ...number(code.length), ...code),
  ]);
}

function run(bytes, argument, imports = {}) {
  const { exports } = new WebAssembly.Instance(
    new WebAssembly.Module(countInstructions(Buffer.from(bytes))),
    imports,
  );
  const before = exports.instructions.value;
  return { answer: exports.f(argument), ran: Number(exports.instructions.value - before) };
}

const BLOCK_OF_NOTHING = 0x40;

describe('counting instructions', () => {
  it('counts a loop as often as it goes round', () => {
    const countdown = moduleOf([
      0x03,
      BLOCK_OF_NOTHING, //    loop
      0x20,
      0,
      0x41,
      1,
      0x6b, //      one less
      0x22,
      0,
      0x0d,
      0, //            round again unless it is zero
      0x0b,
      0x20,
      0, //             end
    ]);
    expect(run(countdown, 1)).toEqual({ answer: 0, ran: 4 + 5 });
    expect(run(countdown, 1000)).toEqual({ answer: 0, ran: 4 + 5 * 1000 });
  });

  it('counts the branch that is taken and not the other', () => {
    const choice = moduleOf([
      0x20,
      0,
      0x04,
      0x7f, //       if
      0x41,
      11, //                    11
      0x05, //                      else
      0x01,
      0x01,
      0x41,
      5, //         nothing, twice, and 5
      0x0b,
    ]);
    expect(run(choice, 1)).toEqual({ answer: 11, ran: 5 });
    expect(run(choice, 0)).toEqual({ answer: 5, ran: 7 });
  });

  it('counts what runs before a throw and after it is caught', () => {
    const caught = moduleOf([
      0x06,
      BLOCK_OF_NOTHING, //    try
      0x08,
      0, //                     throw
      0x07,
      0,
      0x01,
      0x01, //       catch, and nothing, twice
      0x0b,
      0x20,
      0,
    ]);
    expect(run(caught, 3)).toEqual({ answer: 3, ran: 2 + 3 + 2 });
  });

  it('goes to one of several places', () => {
    const table = moduleOf([
      0x02,
      BLOCK_OF_NOTHING,
      0x02,
      BLOCK_OF_NOTHING,
      0x20,
      0,
      0x0e,
      1,
      0,
      1, //    out of the inner block for 0 and of both for the rest
      0x0b,
      0x41,
      21,
      0x0f, //      21
      0x0b,
      0x41,
      22, //            22
    ]);
    expect(run(table, 0)).toEqual({ answer: 21, ran: 4 + 2 });
    expect(run(table, 5)).toEqual({ answer: 22, ran: 4 + 2 });
  });

  // 0x0b ends a block, 0x03 begins a loop and 0x0c leaves one. Read as instructions, any of the bytes
  // below would cut the function up elsewhere.
  it('does not take the bytes of an operand for instructions', () => {
    const sixteen = (byte) => Array(16).fill(byte);
    const operands = moduleOf([
      0x43,
      ...Array(4).fill(0x0b),
      0x1a, //                  a float, dropped
      0x44,
      ...Array(8).fill(0x0b),
      0x1a, //                  a double
      0x42,
      0x8b,
      0x8b,
      0x0b,
      0x1a, //                        a long
      0xfd,
      0x0c,
      ...sixteen(0x0b),
      0x22,
      1, //               sixteen bytes
      0x20,
      1,
      0xfd,
      0x0d,
      ...sixteen(0x03),
      0x21,
      1, //      a shuffle of them
      0x41,
      0,
      0x20,
      1,
      0xfd,
      0x0b,
      0,
      0x0b, //               stored
      0x41,
      0,
      0x20,
      1,
      0xfd,
      0x54,
      0,
      0x0c,
      0x0b,
      0x21,
      1, // one byte of them loaded
      0x20,
      1,
      0xfd,
      0x15,
      0x0b,
      0x1a, //                     one byte of them read
      0x41,
      0,
      0x41,
      3,
      0x41,
      11,
      0xfc,
      0x0b,
      0, //           a stretch of memory filled
      0x41,
      0,
      0x28,
      2,
      0x0c,
      0x1a, //                        a number loaded
      0x20,
      0,
      0x20,
      0,
      0x20,
      0,
      0x1c,
      1,
      0x7f, //            one of two
    ]);
    expect(run(operands, 9).answer).toBe(9);
    // The fill's eleven bytes too.
    expect(run(operands, 9).ran).toBe(6 + 2 + 3 + 3 + 4 + 3 + 4 + 11 + 3 + 4 + 1);
  });

  it('counts every byte that a copy or a fill moves', () => {
    const copy = moduleOf([0x41, 0, 0x41, 0, 0x20, 0, 0xfc, 0x0a, 0, 0, 0x20, 0]);
    const fill = moduleOf([0x41, 0, 0x41, 3, 0x20, 0, 0xfc, 0x0b, 0, 0x20, 0]);
    for (const moves of [copy, fill]) {
      expect(run(moves, 0)).toEqual({ answer: 0, ran: 6 });
      expect(run(moves, 65536)).toEqual({ answer: 65536, ran: 6 + 65536 });
    }
  });

  it('counts past a stretch longer than one byte can say', () => {
    for (const length of [60, 61, 62, 63, 64, 126, 127, 128, 8190, 8192, 20000]) {
      const nothing = Array(length).fill(0x01);
      expect(run(moduleOf([...nothing, 0x20, 0]), 1).ran).toBe(length + 2);
    }
  });

  it('leaves the numbers of imported globals as they were', () => {
    const imports = section(2, 1, 1, ...Buffer.from('m'), 1, ...Buffer.from('g'), 3, 0x7f, 0);
    const second = moduleOf([0x23, 1], { imports });
    expect(run(second, 0, { m: { g: 5 } })).toEqual({ answer: 7, ran: 2 });
  });

  it('refuses an instruction it does not know', () => {
    expect(() => countInstructions(Buffer.from(moduleOf([0x20, 0, 0x12, 0])))).toThrow(
      'an instruction this does not know: 0x12',
    );
  });
});
