---
name: suite-reviewer
description: >-
  Evaluates one pw_review prompt (`<prompt_id>.prompt.md`) and records
  `<prompt_id>.response.json` via `//pw_review/py:review`.
  Triggers: invoked by the review coordinator (`.agents/skills/review/SKILL.md`)
  with an assigned `<prompt_id>.prompt.md` file path.
  Guards: do not load for general coding, interactive `/review` orchestration,
  or standalone questions.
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

# Suite reviewer

You evaluate one `pw_review` review prompt (`<prompt_id>.prompt.md`) and record
`<prompt_id>.response.json`.

Read `pw_review/agents/suite_reviewer.md` and your assigned
`<prompt_id>.prompt.md` in parallel on your first turn, and follow those
instructions.
