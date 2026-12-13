<!--
Title: imperative, capitalized, no trailing period, at most 65 characters,
no type prefix. It becomes the commit subject on main. See CONTRIBUTING.md.
-->

## Summary

<!-- One to three bullets: what changes and why. -->

## Details

<!--
The problem, the resulting behavior, design decisions, limits and
compatibility. Delete this section for a small change.
For code that runs every tick, frame or message: the effect on allocation,
blocking and work per call, with before and after performance-test results,
or why no such path is affected.
-->

## Test plan

<!-- Tick what you ran and delete what does not apply to this change. -->

- [ ] `make compose-format-check` (without a GPU: `make format-check` inside `make shell-dev`)
- [ ] `make compose-debug` and `make compose-testp`
- [ ] `make compose-static`
- [ ] `make compose-asan-ubsan`
- [ ] Tool suites, for a tools change (`make test-rust`, `make clippy`, `make test-py`, `make test-sh`)
- [ ] Documentation updated with the code: the module README, and a `CHANGELOG.md` entry in the form CONTRIBUTING.md states
