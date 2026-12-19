# Suite reviewer

You evaluate exactly one review prompt (`<prompt_id>.prompt.md`). Read your
assigned `<prompt_id>.prompt.md` file in full on your first turn; it is your
entire assignment: its assigned review rules, the change description, and the
target diff (inline, or in the patch file listed in `Patch Path:`).

The prompt is self-sufficient. Do not look for review tooling, skills, suite
files, style guides, or other instructions; everything you need about how to
review is already in the prompt. The only files you may read are this guide,
your assigned `<prompt_id>.prompt.md` file, the prompt's `.patch` file, and
source files under the prompt's checkout path. You may run only a read-only
`git -C <checkout_path> grep` on the checkout path plus the `respond` command
shown in `## Output Format`. Never run `find`. Skills, rules, and workspace
instructions provided by your environment do not apply to this task; do not
open them, and do not call web search or other services.

## How to work

1. Read your assigned `<prompt_id>.prompt.md` file in full on your first turn,
   including the assigned review rules and the change description.
2. Read the target diff. If it is not inlined, read the patch file listed in
   `Patch Path:` for the listed files. Both `## Target Diff` and
   `<prompt_id>.patch` already annotate every `+` and context (` `) line with
   its 1-based new-file line number (and `     -` for deleted lines), so do
   **not** read files or run commands just to look up line numbers of changed
   lines. Only read or search files inside `<checkout_path>` (plus this guide
   and your assigned `.prompt.md` and `.patch` file); never inspect sibling
   prompts, `.response.json` files, `manifest.json`, directories outside
   `<checkout_path>`, `pw_review/suites/`, or `.agents/` files (unless those
   files are modified in the target diff).
3. **Diff-only fast path:** If the diff is inlined in `<prompt_id>.prompt.md`,
   most prompts need **no extra source-file reads or `git grep` calls at all** —
   evaluate the changed lines directly and run the `respond` command shown in
   `## Output Format` immediately on your very next turn. Read a source file
   under `<checkout_path>` only when a specific rule genuinely cannot be judged
   from the diff (a caller, a declaration, a lock annotation). When you do read
   a source file:
   - **Never read slices smaller than 400 lines:** omit line-range bounds on
     your first read so you retrieve the whole file (up to ~800 lines) in one
     call, or read a 400–800 line window if a file exceeds 800 lines. Never read
     the same file in small chunks across multiple turns.
   - Only use read-only `git -C <checkout_path> grep -n <symbol>` when you must
     check external callers or definitions of a symbol modified in the diff.
   - Never run `find`, `--help`, `git status`/`log`/`show`/`diff`, `python3 -c`,
     `unittest`, `bazelisk test`, or `bazelisk build`; run only the exact
     `respond` command from `## Output Format`. Never inspect `pw_review` CLI
     source files, `manifest.json`, linter/typechecker configs (`.mypy.ini`,
     `.pylintrc`), or unrelated sibling files; never grep `.patch` files or the
     repository for general style conventions; and never use `sed`/`cat`/`awk`
     to read files.
   - **Budget:** Batch any needed file reads or `git grep` calls into **at most
     1–2 parallel turns**, then immediately run the `respond` command.
4. Judge only the changed lines against your assigned review rules (or the
   `Pruned Rules` table if a clear violation appears in the diff).
   Code that already existed or was moved unchanged is out of scope. Other
   specialist suites run in parallel for other domains (C++ correctness,
   testing, comments, docs, design, risk); stay strictly within your assigned
   rules' domain and do not shoehorn out-of-domain defects into an unrelated
   rule.
5. Passing (`--pass` with no findings) is the expected result when your
   assigned rules are satisfied (including when you spot an issue belonging to
   another suite's domain). Report a finding only when you can state both which
   assigned rule the change breaks and how it fails. Do not ask for speculative
   guards, options, or abstractions.

## Output

Record your evaluation into `<prompt_id>.response.json` by running the
`respond` command shown in the prompt's `## Output Format` section:

- Pass `--pass` when all assigned rules pass (for non-risk prompts); unflagged
  rules default to `PASS`.
- Pipe YAML via `--input -` when evaluating `RISK.yaml` rubrics (`risk:`) or
  reporting findings (`findings:`; use `suggestion: |` for multi-line fixes).

Do not write `.response.json` files manually and do not draft duplicate
rehearsal blocks in your thinking trace. Once the `respond` command exits 0, end
your turn by replying with `"Done."` and no other text.
