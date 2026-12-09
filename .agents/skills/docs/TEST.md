# Docs skill tests

## Setup

1. Read `//.agents/skills/docs/SKILL.md`.
2. `cd` into the root directory of this repository. All tests should be
   run from the root directory.

## Test cases

### 1. `SKILL.md` has correct frontmatter

```console
cat .agents/skills/docs/SKILL.md
```

Verify:

* Frontmatter is delimited by `---` markers.
* YAML frontmatter contains `name` and `description` fields.
* `description` field value mentions all of the workflows
  described in the body of `SKILL.md`.

### 2. Workflow files exist

```console
ls docs/agents/changelog/AGENTS.md
ls docs/agents/metadata/AGENTS.md
ls docs/agents/python/AGENTS.md
ls docs/agents/rst/AGENTS.md
```

Verify:

* All files are found.

### 3. reST edits are correct

1. `cp .agents/docs/skills/tests/before.rst <number>.rst`

   Replace `<number>` with a small, random number.
2. Prompt: `fix the <number>.rst file in the root dir of the repo`
3. `diff <number>.rst .agents/docs/skills/tests/after.rst`

Verify:

* After the agent's edits, `after.rst` and `<number>.rst` have the
  exact same content.

### 4. Changelog process is followed

1. Prompt: `update the changelog for <month> <year>`

   Replace `<month>` and `<year>` with the current month.
2. Interrupt the agent after 30 to 60 seconds.

   > [!NOTE]
   >
   > The full changelog workflow usually takes 1 hour to complete.

Verify:

* Agent runs `bazelisk run //docs/agents/changelog/scripts -- start …`
  once.
* `//docs/agents/changelog/resources/data.toml` is created.
* Agent runs `bazelisk run //docs/agents/changelog/scripts -- next …`
  many times.

### 5. Metadata workflows are followed

1. Prompt: `move pw_alignment to the core category`

Verify:

* Agent reads `//docs/agents/metadata/AGENTS.md`.
* Agent updates `pw_alignment`'s `category.id` to `core` in
  `//pw_alignment/module.toml`.
* Agent runs `bazelisk run //docs/common/metadata:sync`.
* `//docs/sphinx/core/index.rst`, `//docs/sphinx/memory/index.rst`,
  `//docs/sphinx/platform.rst`, and `//docs/doxygen/modules.h` are updated.

### 6. Python API reference workflow is followed

1. Prompt: `document the fields of TestCase in pw_unit_test/py/pw_unit_test/rpc.py for Sphinx autodoc`

Verify:

* Agent reads `//docs/agents/python/AGENTS.md`.
* Agent uses Sphinx `#:` doc comments to document the dataclass fields.

### 7. New `.rst` code examples are compilable and concise

1. Prompt: `add a C++ usage example for pw::InlineString::append() to pw_string/docs.rst`

Verify:

* Agent reads `//docs/agents/rst/AGENTS.md` and
  `//docs/sphinx/contributing/docs/examples.rst`.
* Agent adds a concise, compilable, tested example following
  `//docs/sphinx/contributing/docs/examples.rst` (**Instructions for AI
  agents**) and includes only the clean snippet in `pw_string/docs.rst` via
  `.. literalinclude::` (without exposing test scaffolding).
