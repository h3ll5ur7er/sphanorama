/**
 * The primitives under the generated codec: the TypeScript half of `contracts/cpp/sphanorama/wire.h`.
 * Written by hand on both sides, because the bounds checks are here (ADR 0013). Little-endian, as
 * WebAssembly's memory is.
 */

const UTF8 = {
  encoder: new TextEncoder(),
  // Without the option a leading byte order mark is dropped, and here it is part of the string.
  decoder: new TextDecoder('utf-8', { ignoreBOM: true }),
};

export class Writer {
  private parts: Uint8Array[] = [];
  private length = 0;

  bool(value: boolean): void {
    this.push(new Uint8Array([value ? 1 : 0]));
  }

  i32(value: number): void {
    const buffer = new ArrayBuffer(4);
    new DataView(buffer).setInt32(0, value | 0, true);
    this.push(new Uint8Array(buffer));
  }

  f64(value: number): void {
    const buffer = new ArrayBuffer(8);
    new DataView(buffer).setFloat64(0, value, true);
    this.push(new Uint8Array(buffer));
  }

  u64(value: bigint): void {
    const buffer = new ArrayBuffer(8);
    new DataView(buffer).setBigUint64(0, value, true);
    this.push(new Uint8Array(buffer));
  }

  /** Half a surrogate pair crosses as U+FFFD, since UTF-8 has no form for it. */
  string(value: string): void {
    const encoded = UTF8.encoder.encode(value);
    this.i32(encoded.length);
    this.push(encoded);
  }

  bytes(value: Uint8Array): void {
    this.i32(value.length);
    this.push(value);
  }

  count(value: number): void {
    this.i32(value);
  }

  finish(): Uint8Array {
    const out = new Uint8Array(this.length);
    let at = 0;
    for (const part of this.parts) {
      out.set(part, at);
      at += part.length;
    }
    return out;
  }

  private push(part: Uint8Array): void {
    this.parts.push(part);
    this.length += part.length;
  }
}

/**
 * Once a read runs past the end the reader has failed, and every later read is a zero. Callers check `ok`
 * once, at the end, as on the C++ side.
 */
export class Reader {
  private view: DataView;
  private at = 0;
  private failed = false;

  constructor(private readonly data: Uint8Array) {
    this.view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  }

  get ok(): boolean {
    return !this.failed;
  }

  bool(): boolean {
    if (!this.take(1)) return false;
    return this.view.getUint8(this.at - 1) !== 0;
  }

  i32(): number {
    if (!this.take(4)) return 0;
    return this.view.getInt32(this.at - 4, true);
  }

  f64(): number {
    if (!this.take(8)) return 0;
    return this.view.getFloat64(this.at - 8, true);
  }

  u64(): bigint {
    if (!this.take(8)) return 0n;
    return this.view.getBigUint64(this.at - 8, true);
  }

  string(): string {
    const bytes = this.bytes();
    return UTF8.decoder.decode(bytes);
  }

  bytes(): Uint8Array {
    const length = this.i32();
    if (this.failed || length < 0 || !this.take(length)) {
      this.failed = true;
      return new Uint8Array(0);
    }
    return this.data.subarray(this.at - length, this.at);
  }

  count(): number {
    const value = this.i32();
    // Each element takes at least a byte, so a larger count is corrupt, and would be an allocation of
    // gigabytes.
    if (this.failed || value < 0 || value > this.data.length - this.at) {
      this.failed = true;
      return 0;
    }
    return value;
  }

  private take(size: number): boolean {
    if (this.failed || this.at + size > this.data.length) {
      this.failed = true;
      return false;
    }
    this.at += size;
    return true;
  }
}
