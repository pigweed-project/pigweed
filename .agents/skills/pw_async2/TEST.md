# pw_async2 skill tests

## Setup

1. Read `//.agents/skills/pw_async2/SKILL.md`.
2. `cd` into the root directory of this repository. All tests should be
   run from the root directory.

## Test cases

### 1. `SKILL.md` has correct frontmatter

```console
cat .agents/skills/pw_async2/SKILL.md
```

Verify:

- Frontmatter is delimited by `---` markers.
- YAML frontmatter contains `name` and `description` fields.
- `description` field value mentions all of the workflows
  described in the body of `SKILL.md`.

### 2. Workflow files exist

```console
ls .agents/skills/pw_async2/references/*.md
```

Verify:

- Files for channels, coroutines, leaf futures, testing, and top-down design
  exist.

### 3. Check async2 code is idiomatic and contract-compliant

Prompt: Ask the agent to write an async2 library, e.g. for a hardware
peripheral with a custom leaf driver layer and a composite middleware layer.

Verify:

- All user-facing APIs return futures directly (no `Result<Future>` or
  `ValueFuture` for new operations).
- Every future definition satisfies the `Future` concept (`static_assert`).
- There is no coroutine-based code unless requested.
- Pendable functions either do not exist or are limited to one or two small,
  low-level internal helpers.
- Operations are lazy (no resource work started before first `Pend()`), and
  dropping or overwriting a running future cancels synchronously with no
  borrowed-buffer/DMA hazard or dangling `FutureCore` list membership.
- Providers document their lifetime contract and single-threaded vs. thread/ISR
  boundaries, and never strand running futures.
- Futures are inert after returning `Ready` (release provider associations and
  wakers; return value does not borrow internal future storage; assert on
  invalid re-`Pend()`).
- Composites cancel unfinished children on `Ready` and do not leak wakes.
- Tests correctly use `DispatcherForTest`, step through wakes, and uphold
  task/dispatcher teardown ordering.
