/**
 * The core's Result, for the adapters: a failure reaches the core as a StatusCode it can act on, and not as
 * an Error that somebody would have to catch and interpret (ADR 0006).
 */
import type { Result, Status, StatusCode } from '../../../contracts/ts/contracts';

export type { Result, Status, StatusCode };

export function ok<T>(value: T): Result<T> {
  return { ok: true, value };
}

export function err<T>(code: StatusCode, component: string, detail = ''): Result<T> {
  return { ok: false, status: { code, component, detail } };
}
