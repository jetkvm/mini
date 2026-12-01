# PR Rules

- **Small, focused PRs:** one change per PR, no drive-by refactors.
- **No prose comments:** never narrate code or tests; comment only non-obvious hardware, memory, timing, or protocol constraints.
- **UI PRs:** include screenshots of each affected UI state in the PR description.
- **Device verification:** CI runs host/UI suites.
  - **Regular PRs:** targeted `integration` / `e2e` tests.
  - **Memory / system-resource PRs:** also run `tools/combined_load/run.sh <bench>` (`short`).
  - **Releases (and OTA / leak-risk PRs):** `tools/combined_load/run.sh <bench> --list=full` plus full `integration` and `e2e`.
