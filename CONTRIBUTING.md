# Contribute to liberps

Reports, questions and changes are welcome. For a larger change, open an issue first, so that nobody works in vain.

## What fits

- **One ring.** Sub-rings and connected rings of G.8032 are not planned now.
- **No dependencies.** The library needs a C11 compiler, and threads and a clock that a NOS can replace.
- **Neutral.** No names of companies, products or SDKs in code, comments, documents or commit messages. Examples use the
  imaginary `sdk_...` functions.
- **No text from the Recommendation.** ITU-T G.8032 is © ITU. Cite the clause, and say it in your own words.

A fault that lets a stranger crash a switch or open a loop belongs in a [private report](SECURITY.md), not in an issue.

## Build and test

You need a C compiler and GNU make; some targets also use Python 3. Nothing here needs root.

```sh
make -j8 test        # the library, the tools, unit tests, scenarios and 300 random rings
```

| You have changed | Run also | It needs |
|---|---|---|
| C code | `make check` and `make check-cxx`: two compilers, sanitizers, C++17 | clang |
| C code, before the pull request | `make lint` | Python packages of `tests/lint/requirements.txt`; it skips tools that you do not have |
| `src/rt/`, `src/cc/`, `apps/` | `make lab-check` and `make check-examples` | |
| `src/platform/linux/`, `src/rt/linux/` | `make e2e` | Linux with user namespaces |
| frames, or anything with bytes in it | `make check-cross`: two of these CPUs are big endian | Docker |
| public headers, build files, guides | `make check-use` | CMake, pkg-config |
| anything in `docs/` | `python3 tools/docsite/build.py` | |

The CI runs all of them. [docs/TESTING.md](docs/TESTING.md) says what each one proves, and how to repeat a failure.

## Find your way

| Directory | Content | Good to know |
|---|---|---|
| `src/core/` | the protocol; `fsm.c` is Table 10-2, row by row | no I/O, no clock, no threads: the caller gives the time |
| `src/cc/` | CCM frames and the state of an endpoint | |
| `src/rt/` | thread, queues, rings, self-test, `erps_main()` | functions of the platform run without a lock |
| `src/cli/` | commands; the table in `cli.c` is the list of them | |
| `src/platform/` | Linux bridges, the simulated switch, the simulator | uses only the public headers and is replaceable |

[docs/DESIGN.md](docs/DESIGN.md) explains how it works and why it is built like this.

## Rules for code

- **A fix comes with a test** that fails without it. A new row, timer or command comes with one too.
- **Block before you open.** A port opens only after the platform has confirmed every block. No change may weaken this.
- **Check everything from outside:** frames, commands, configuration, and return values of the platform.
- **C11 that is also C++17,** without warnings. Read and write frames byte by byte, never through a structure.
- **Internal functions** begin with `erpsi_`, public ones with `erps_`. `make test` checks it.
- **Style:** format what you have changed with `git clang-format`. Comments say why; the code says what.
- **Documents:** short sentences and plain words. A command or a program in a guide must work as it stands there.

## Connect another platform

A platform is one table of functions, `erps_platform_t` in [erps_rt.h](include/erps/erps_rt.h). For your own switch it lives in your
product, and nothing has to change here: [Integrate in 7 steps](docs/SEVEN-STEPS.md) shows how.

A platform that everybody can use, for example another operating system with an open interface, can become part of
liberps:

1. Put it in `src/platform/<name>/`, with only the public headers. [src/platform/linux/](src/platform/linux/) is the model.
2. Put its program in `apps/`, a few lines around `erps_main()`, and build it only where it can run.
3. Let `--self-test` pass on it, and write a test in `tests/<name>/` that breaks a link in a ring and looks for loops.
4. Threads, clock and memory of an operating system are macros in a porting header, not `#ifdef` in the library
   ([porting header](docs/INTEGRATION.md#8-the-porting-header)).
5. Write a page in `docs/` that says what the user needs and what can go wrong.

## The documentation

The site is made from the Markdown files in `docs/` and the fragments in `tools/docsite/pages/`. Change those, never the
`.html` files, then run `python3 tools/docsite/build.py` and commit the result as well; the CI compares them. The drawings are
code: [tools/docsite/drawings.py](tools/docsite/drawings.py).

## Pull requests

1. One subject per pull request. The first line of a commit message says what is different now.
2. Add a line to [CHANGELOG.md](CHANGELOG.md) if a user will notice the change.
3. Say which checks you have run, and on which switch if you had one.

New files need the two license lines at the top, as the others have them. Your contribution is under the
[Apache-2.0](LICENSE) license like the rest (its section 5), and you must have the right to give it: ask your employer if you
are not sure.
