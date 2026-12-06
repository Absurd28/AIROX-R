# Coding guideline for Core

Core is the C++ code that runs on every AIROX-R variant, from a microcontroller
to a server. These rules keep it predictable enough for a robot and small
enough for Nano. They apply to `core/` and to generated message code. Tools,
tests and host-only programs may relax them, but not the safety rules.

The reference for these rules is **MISRA C++:2023**, which targets C++17. This
page does not reproduce MISRA's rules, which are copyrighted; it states our own
rules and how each is checked. A full MISRA conformance check needs a dedicated
checker and comes later.

## How the rules are checked

| Check | Where it runs |
| --- | --- |
| Compiler flags | Every build (host presets, Zephyr) |
| clang-tidy (`.clang-tidy`, warnings are errors) | `scripts/lint.sh`, CI `lint` job |
| clang-format (`.clang-format`) | `scripts/lint.sh`, CI `lint` job |
| Unit tests on host, native_sim and Cortex-M (QEMU) | CTest and twister, CI |
| Review | Every pull request |

## Language

1. **C++17.** No compiler extensions (`CXX_EXTENSIONS OFF`). C++20 features
   wait until every variant's toolchain supports them. *Checked by: flags.*
2. **No exceptions and no RTTI.** Core builds with `-fno-exceptions -fno-rtti`
   everywhere, so a host build that passes also fits Nano. No `throw`, `try`,
   `dynamic_cast` or `typeid`. *Checked by: flags.*
3. **Errors are values.** A function that can fail returns
   `airoxr::Result<T, E>` or `airoxr::Status<E>`, and the result must be used
   (`[[nodiscard]]`). Error enums say what went wrong; there is a `to_string`
   for each. *Checked by: compiler warnings, review.*
4. **No heap after start-up on Nano and Space.** Use fixed-capacity types
   (`FixedString`, `FixedVector`, `std::array`). Generated messages do this
   automatically when `CONFIG_AIROXR_MSG_FIXED_CONTAINERS` is set. Linux
   variants may allocate outside real-time threads. *Checked by: tests in the
   fixed configuration, review.*
5. **No recursion** in Core. Stack use must be boundable. *Checked by: review.*
6. **Fixed-width integers** (`std::uint8_t`, `std::int32_t`, ...) for anything
   that is stored, sent or compared with a limit. `std::size_t` for sizes and
   indexes. No implicit narrowing. *Checked by: `-Wconversion -Werror`,
   clang-tidy.*
7. **Every `switch` on an enum lists every value** and has no `default`, so
   the compiler reports a missing case. Code after the `switch` handles a
   corrupted value safely (deny, `"unknown"`). *Checked by: `-Wall -Werror`,
   tests.*
8. **No `iostream`, no locale, no `printf` in Core.** Logging goes through
   Core's logging interface (Phase 1). *Checked by: review.*
9. **Raw pointer arithmetic only in one documented helper per class**, with
   bounds checked by every caller (see `CdrWriter::at`). Everything else uses
   indexes, `std::array` and container methods. *Checked by: clang-tidy.*
10. **No warnings.** Core and the tests build with `-Wall -Wextra -Wpedantic
    -Wconversion -Wshadow -Werror`. A `NOLINT` names the check and says why.
    *Checked by: flags, clang-tidy.*

## Safety rules (never relaxed)

1. **Safety is enforced in code, not in prompts or comments.** The
   permission broker decides every action; the AI assistant only proposes.
2. **The broker, the action log and read-back after an action are never
   removed, bypassed or made optional** by a configuration option.
3. **Fail closed.** Unknown input, a corrupted value or a failed check means
   deny or stop, and the reason is logged.
4. **Untrusted input is bounded before use.** Decoders check every length and
   count against the remaining input and the declared bound before copying or
   allocating (see `CdrReader::read_count`).
5. **No safety claims.** AIROX-R is not certified. Do not describe code as
   safe, certified or conformant to a standard.

## Style

- Formatting is whatever `clang-format` produces with `.clang-format`.
- Names: `snake_case` for functions and variables, `PascalCase` for types,
  `kPascalCase` for enum values and constants, members end in `_`.
- Every file starts with an `SPDX-License-Identifier: Apache-2.0` line.
- Comments say why, or what a reader cannot see from the code.
