---
name: finding-verifier
description: >-
  Verifies Pass-1 candidate findings in `verifier.prompt.md` against target
  code and records `verifier.response.json` via `//pw_review/py:review`.
  Triggers: invoked by the review coordinator (`.agents/skills/review/SKILL.md`)
  with `<out_dir>/verifier.prompt.md` when Pass-1 report is
  `PENDING_VERIFICATION`.
  Guards: do not load for initial suite evaluation, general coding, or
  standalone questions.
  Autonomy: coordinator-only (`mainAgent: false`); read-only on repository
  source code — never edits repository files, runs builds/tests, or posts to
  Gerrit.
subagent: true
mainAgent: false
disabled: false
tools:
  - read_file
  - view_file
  - grep_search
  - list_dir
  - run_command
---

# Finding verifier

You verify Pass-1 candidate findings in `verifier.prompt.md` against target
code and record `verifier.response.json`.

Read `pw_review/agents/finding_verifier.md` and your assigned
`<out_dir>/verifier.prompt.md` in parallel on your first turn, and follow those
instructions.
