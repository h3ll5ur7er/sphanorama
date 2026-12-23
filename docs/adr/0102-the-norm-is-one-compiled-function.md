# 0102 — The norm of a quaternion is one compiled function

**Status:** accepted; amends [0062](0062-the-rotation-solver-is-a-utility-and-the-eigensolver-moves-into-the-core.md),
whose norm fused its multiplications by hand

## Context

A gate checks the norm of a quaternion and its callers divide by it. A compiler that may fuse a
multiplication with an addition does so in one place and not in another, and then the two disagree in the
last digit. At the ends of the admissible range that turned an admitted rotation into the identity. ADR 0062
settled it with `std::fma`, whose rounding the language fixes. WebAssembly has no such instruction and calls
a routine, and `Rotate` takes a norm on every call.

## Decision

`Norm` is a plain sum of squares in a function that is never inlined. There is one compiled copy, so every
caller gets the same rounding, whichever it is. The callers need no more than that.

`Quaternion.EveryQuaternionTheGateAdmitsNormalizesToItsOwnRotation` checks it. It can fail only where the
compiler fuses, and no build that ships or that CI runs does. On `clang++ -O3 -ffp-contract=fast
-march=x86-64-v3` it passes, and fails if `Norm` may be inlined.

## Consequences

- A preview of 38 frames went from 4.9 s to 2.2 s in WebAssembly, with the same bytes.
- A norm written out by hand elsewhere can still disagree with this one, so there is none.

## Rejected alternative

**A plain sum for WebAssembly and `std::fma` elsewhere.** It was the first version. It puts the browser's name
into the core, which the layer rule refuses, and the two builds would round differently.
