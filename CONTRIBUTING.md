# Contributing to Apex CSF

How to set up, what a change must pass, and the conventions that keep
contributions consistent. Each convention names the published standard it
follows and the changes this project makes to it; where no widely used
standard exists, the project's own rule is stated in full.

---

## Table of Contents

1. [Ways to Contribute](#1-ways-to-contribute)
2. [Development Environment](#2-development-environment)
3. [Build and Test](#3-build-and-test)
4. [Quality Gates](#4-quality-gates)
5. [Conventions](#5-conventions)
6. [Review and Merge](#6-review-and-merge)
7. [Releases](#7-releases)

---

## 1. Ways to Contribute

| To...                       | Use                                                                                       |
| --------------------------- | ----------------------------------------------------------------------------------------- |
| Report a bug                | The [bug report form](https://github.com/apexedgesystems/apex_csf/issues/new/choose)      |
| Propose a feature           | The [feature request form](https://github.com/apexedgesystems/apex_csf/issues/new/choose) |
| Ask a question              | [SUPPORT.md](SUPPORT.md) and the question form                                            |
| Report a vulnerability      | [SECURITY.md](SECURITY.md) -- privately, never through a public issue                     |
| Change the code or the docs | A pull request against `main`, as described below                                         |
| Report unacceptable conduct | The contact in the [Code of Conduct](CODE_OF_CONDUCT.md) -- privately                     |

For anything larger than a fix, open an issue first so the approach is
agreed before the work is done.

Everyone taking part in the project, in issues, pull requests and reviews,
is expected to follow the [Code of Conduct](CODE_OF_CONDUCT.md). It is the
[Contributor Covenant 2.1](https://www.contributor-covenant.org/version/2/1/code_of_conduct/)
without changes.

---

## 2. Development Environment

Docker is the recommended path -- every toolchain, dependency, and
analysis tool is pre-installed in the images, which are built from the
same Dockerfiles as the ones CI uses:

```bash
make shell-dev        # interactive shell in the dev container
make compose-debug    # or: build directly from the host
```

For native builds you need a C++23 compiler (Clang 21 recommended),
CMake 3.24+, and Ninja; see the README's
[Requirements](README.md#7-requirements) for the optional extras.

---

## 3. Build and Test

```bash
make compose-debug     # configure + build (debug preset)
make compose-testp     # run the C++ test suite in parallel
make test-rust         # Rust CLI tool tests
make test-py           # Python CLI tool tests
make test-sh           # shell tool smoke
make compose-coverage  # coverage build + per-language HTML reports
```

`make help` lists every target, including per-platform cross builds and
firmware.

The build itself stands on one group of tools, the build role under
`tools/build/`: `make tools-build` is its only tool prerequisite, and
[tools/build/README.md](tools/build/README.md) names each tool and what
invokes it. The ops and analysis roles (`tools/ops/`, `tools/analysis/`)
are built on request and nothing in the build depends on them; see
[tools/README.md](tools/README.md) for the layout and for adding a tool.

---

## 4. Quality Gates

A pull request runs the checks below. CI selects them by what the change
touches: a documentation-only change runs the lint job alone, and a change
to shared build files runs everything. Run the ones for your change locally
first.

A `compose-` target runs its check in a development container. The secret
scan and the sanitizers use the CPU container (`dev`). Formatting, the
build, the tests, static analysis and the documentation build use
`dev-cuda`, which needs an NVIDIA GPU and its container runtime. Without
one, format from the CPU container: enter it with `make shell-dev` and run
`make format-check` there. CI runs each job in an image of its own (the
lint job in a lint image), so a local pass is a close check of what CI
will run, not the identical one.

| Check                                     | Run locally                                                                                                                   |
| ----------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------- |
| Formatting and lint hooks                 | `make compose-format-check` (`make compose-format` applies fixes); without a GPU, `make format-check` inside `make shell-dev` |
| Secret scan                               | `make compose-gitleaks`                                                                                                       |
| Platform, release and CI tables           | `make check-platforms check-release-paths check-ci-classify`                                                                  |
| Build and C++ tests                       | `make compose-debug` then `make compose-testp`                                                                                |
| Address and undefined-behavior sanitizers | `make compose-asan-ubsan`                                                                                                     |
| Static analysis (clang-tidy)              | `make compose-static`                                                                                                         |
| API documentation, zero warnings          | `make compose-docs-check`                                                                                                     |
| Rust tools                                | `make test-rust` and `make clippy`                                                                                            |
| Generated headers and dictionaries        | `make check-cdef` and `make check-data-db`                                                                                    |
| Python tools                              | `make test-py`                                                                                                                |
| Shell tools                               | `make test-sh`                                                                                                                |

`make list-checks` lists every check the project defines, including the
ones that run nightly rather than on a pull request.

---

## 5. Conventions

### Versioning

Apex CSF follows
[Semantic Versioning 2.0.0](https://semver.org/spec/v2.0.0.html) without
changes. The major version is 0, the initial development phase in which the
specification lets anything change: a minor release may contain breaking
changes, and every one is marked in the changelog.

The public API that a breaking change is measured against is what a user of
a release builds against or exchanges bytes with:

- the headers in each library's `inc/` directory and the library targets
  that export them;
- the plugin interface in
  [PluginInterface.hpp](src/system/core/infrastructure/system_component/posix/inc/PluginInterface.hpp),
  versioned by `APEX_PLUGIN_ABI_VERSION`;
- formats and protocols, on the wire and on disk: the contracts under
  [compat/](compat/README.md) (TPRM payloads) and
  [APROTO](src/system/core/infrastructure/protocols/aproto/README.md);
- the command lines of the [tools](tools/README.md), and the keys of TPRM
  and configuration files;
- the `apex_add_*` CMake functions ([cmake/apex](cmake/apex/README.md))
  and the targets `make help` lists.

Tests, demos, CI workflows and the implementation files in a library's
own `src/` directory are not part of it. Naming the boundary freezes
nothing while the major version is 0.

### Changelog Entries

`CHANGELOG.md` follows
[Keep a Changelog 1.1.0](https://keepachangelog.com/en/1.1.0/): an
`Unreleased` section at the top, releases newest first with ISO 8601
dates, and entries grouped under `Added`, `Changed`, `Deprecated`,
`Removed`, `Fixed` and `Security`. That standard does not say how an entry
is written, so the project adds these rules. Their aim is a changelog that
is comprehensive and concise: every change a user would notice is there,
in one sentence.

1. **What earns an entry.** Every change that someone building on,
   building, or deploying Apex CSF would notice. Refactors, test-only
   changes and CI housekeeping with no visible effect need none. A
   correction to something added since the last release has no entry of
   its own: add its pull request to the entry for the feature, and keep
   there anything the correction requires a reader to do.
2. **One sentence.** State the result for the reader, leading with the
   API, component or tool affected, under the name the tree has now. Add
   a second sentence only for something the reader must do or a
   compatibility limit they need to know.
3. **The pull request.** End with the pull request in parentheses, as a
   link. An entry that covers several pull requests lists each. Automated
   dependency updates share one entry per release that links to their
   list; an update that clears a published advisory has its own entry
   under `Security`.
4. **Breaking changes.** Begin the entry with `**Breaking:**`, say what to
   do about it, and place it at the top of its section.
5. **Where it goes.** At the top of its section, below any breaking
   entries, so each section reads newest first.
6. **What stays out.** How the change works, measurements, test lists and
   the history of the fix belong in the pull request description.

```markdown
- Cached scalar Legendre evaluation from precomputed tables
  (`ScalarTables`) for repeated calls up to a fixed degree.
  ([#167](https://github.com/apexedgesystems/apex_csf/pull/167))
- **Breaking:** `SystemLog::setNonBlocking`, which had no effect. Delete
  the call. ([#190](https://github.com/apexedgesystems/apex_csf/pull/190))
```

### Commits and Pull Request Titles

A pull request is merged as one commit whose subject is the pull request
title, so the title follows the rule for a commit subject. The project
uses its own rule here rather than a prefix scheme such as Conventional
Commits:

- Imperative voice, capitalized, no trailing period: "Add CMake workflow
  presets", not "Added" or "Adds".
- At most 65 characters, so the subject fits in 72 with the pull request
  number appended.
- No type prefix (`feat:`, `fix:`, `chore:`) and no ticket number.
- Code identifiers as written, without backticks.

Commit messages on the branch describe the change as present fact and
explain why it is correct; they do not narrate how the work went.

### Pull Request Description

The description is where the detail lives. The template provides three
sections:

- **Summary** -- one to three bullets: what changes and why.
- **Details** -- the problem, the resulting behavior, design decisions,
  limits and compatibility. Leave it out of a small change.
- **Test plan** -- a checklist of what was run, with results.

Describe the final change, not the path to it.

A change to code that runs every tick, frame or message also says, in
Details, what it does to allocation, blocking and the work done per call,
and under which target or configuration that holds. Give before and after
results from the library's performance tests (its `ptst/` directory) under
the same build and workload, or say why no such path is affected. A
passing test suite shows correctness, not that a deadline is met.

### Code and Documentation

- Formatting is mechanical: `make compose-format`, or `make format` inside
  `make shell-dev`, applies the formatter settings committed at the
  repository root (clang-format, cmake-format, shfmt, black, cargo fmt,
  prettier). `toolkeeper.toml` names each tool, its version and the files
  it reads.
- Zero warnings from the compiler, the linters and the documentation
  build.
- ASCII only, in every file.
- No `TODO` or `FIXME`, and no commented-out code: finish it, file an
  issue, or leave it out.
- Comments and documents say what the code does and why it is shaped
  that way, never how it used to be.
- New behavior comes with tests; a fix comes with the test that fails
  without it.
- Each library has one `README.md`. Update it in the same pull request as
  the code it describes.

### Licensing

Contributions are accepted under the project's [MIT License](LICENSE):
by opening a pull request you agree that your contribution is licensed
under those terms.

---

## 6. Review and Merge

- Every pull request is reviewed by a maintainer (see
  [CODEOWNERS](.github/CODEOWNERS)) and must pass the checks that apply
  to it.
- Keep a pull request small and on one theme; unrelated changes go in
  separate pull requests.
- Pull requests are squash-merged, so the branch history does not need to
  be tidy but the title and description do.
- Before merging, the maintainer checks that the title, the description
  and the changelog entry describe the final revision, and that the test
  plan was run on it.

---

## 7. Releases

Releases are cut from tags by maintainers and published to the
[GitHub Releases](https://github.com/apexedgesystems/apex_csf/releases)
page with the artifacts and provenance described in the README. At a
release the `Unreleased` section of the changelog becomes that version's
section and its release notes.
