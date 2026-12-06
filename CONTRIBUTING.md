# Contributing to AIROX-R

Thank you for your interest. AIROX-R is at an early stage, so the most useful
contributions right now are reviews of the design, small focused pull
requests, and reports of anything unclear.

## Before you start

- Read [docs/design.md](docs/design.md) and the
  [decision records](docs/decisions). A change that goes against a decision
  should start as an issue proposing a new decision record.
- For anything larger than a small fix, open an issue first so we can agree
  on the approach.

## Code rules

- **Core is C++17 with no exceptions, no RTTI and no heap allocation after
  start-up.** Functions that can fail return `airoxr::Result<T, E>`. The host
  build uses the same flags, so CI catches violations.
- Follow [docs/coding-guideline.md](docs/coding-guideline.md), which is based
  on MISRA C++:2023.
- Run `scripts/lint.sh` (clang-format and clang-tidy, installed with
  `pip install -r requirements-lint.txt`). CI runs it too.
- Every new source file starts with `// SPDX-License-Identifier: Apache-2.0`
  (or `#` for scripts and message files).
- Safety rules are enforced in code, never only in prompts or comments. The
  permission broker, the action log and read-back after an action are never
  removed or bypassed.

## Tests

Every change to Core comes with unit tests. Run all variants before opening a
pull request:

```sh
for v in nano edge server space air; do
  cmake --preset "$v-host" && cmake --build --preset "$v-host" && ctest --preset "$v-host"
done
```

If you changed Core, also run its tests on Zephyr (`scripts/zephyr-setup.sh
--sdk` once, then `scripts/zephyr-test.sh`). Say in the pull request what you
ran and what passed. Do not describe something as working unless you ran it.

## Commits and pull requests

- One logical change per pull request, with a clear description of what
  changed and why.
- Write commit messages in the imperative ("Add action log ring buffer").
- By contributing, you agree that your contribution is licensed under the
  Apache License 2.0, as stated in section 5 of the [LICENSE](LICENSE).

## Safety

AIROX-R is not certified for any safety use. Do not describe it as safe,
certified or conformant to a standard in code, docs or pull requests.
