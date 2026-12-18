---
name: docs
description: >-
  Use for ALL documentation-related workflows: rst style guide, module
  metadata and categories, changelog updates, C/C++ API reference (Doxygen),
  Python API reference (autodoc)
---

# Docs

Pigweed has many docs automation workflows. Rather than list them all here,
this skill helps agents decide which workflows are relevant and then routes
them to the full instructions.

## Usage

1. Summarize the user's main goal in a few sentences.
2. If the user's main goal is not docs-related and there is still
   work to be done, STOP HERE.

   > [!WARNING]
   >
   > The docs workflows may reduce your ability to solve the user's
   > main goal because they create high risk of context pollution.

   Examples of WIP main goals unrelated to docs:

   * The root cause of a bug has not yet been found.
   * The user is exploring a new API and it's not yet clear that they're happy
     with the design.
   * Software architecture or system design research.
   * Code implementations or refactors and tests are still failing.

3. Run ALL workflows that are relevant to the user's main goal.

## Workflows

Each of the sections below represents a workflow. Summary:

* rst: Align with Pigweed's reStructuredText (reST) style guide.
* metadata: Manage Pigweed module metadata and documentation categories
  (`//<module>/module.toml` and `//docs/common/metadata/categories.toml`).
* changelog: Update the Pigweed changelog.
* doxygen: Create C/C++ API reference content.
* python: Create Python API reference content (autodoc).
* security: Annotate a vulernability false positive.
* bulletin: Create a security bulletin for a fixed vulnerability.

All workflows follow this pattern:

* `Triggers`: Hints about when to run the workflow. Values in double quotes
  represent example prompts.
* `Guards`: Warnings about when to NOT run the workflow.
* `Path`: The path to the full instructions.

### rst

Triggers:

* `*.rst` files are in context.
* Adding or updating code examples in `*.rst` files.
* "format the rst"
* "rest formatting"
* The user is creating a significant amount of new documentation
  and has asked for help getting it ready to publish.
* A workflow (such as `bulletin` or `changelog`) explicitly requires formatting
  of generated RST files

Guards:

* Do not waste time on reST formatting for first draft content that
  is likely to change a lot, unless required as a completion step by a workflow.
* When the main goal requires only minor docs updates, do not touch
  reST that's unrelated to the main goal.

Path: `//docs/agents/rst/AGENTS.md`

### metadata

Triggers:

* `module.toml` or `categories.toml` is in context.
* A `[ERROR] Docs Categorization Failed` build error occurs.
* The user is adding a new Pigweed module or updating module categories/metadata.
* "update the module categories"
* "categorize this module"

Guards:

* "what modules are in the async category?"
* "update the seed_metadata extension"
* "add metadata to this packet"
* Editing a module's documentation in `//pw_*/docs.rst` without changing its
  metadata or categories in `//<module>/module.toml` or
  `//docs/common/metadata/categories.toml`.

Path: `//docs/agents/metadata/AGENTS.md`

### changelog

Triggers:

* "create a changelog update for mar 2026"

Guards:

* "summarize the rust 1.95 changelog"
* "what is the changelog process for the new API we just created?"
* "analyze this codebase in relation to the c++ 2026 changelog"

Path: `//docs/agents/changelog/AGENTS.md`

### doxygen

Triggers:

* A target in `//docs/doxygen` has failed to build
* The user is creating, updating, or migrating C/C++ API reference content
* A change adds or modifies `@module`, `@submodule`, `@endmodule`, or
  `@endsubmodule` annotations
* The user is adding code examples to Doxygen comments

Guards:

* "search the doxygen docs"

Path: `//docs/agents/doxygen/AGENTS.md`

### python

Triggers:

* The user is creating, updating, or fixing Python API reference content
* A change adds or modifies Sphinx `automodule`, `autoclass`, `autofunction`,
  or `autoattribute` directives, or Python docstrings / `#:` doc comments
  rendered by `autodoc`
* A Sphinx `autodoc` warning or error occurs during `bazelisk build //docs`

Guards:

* General Python implementation or test work that does not touch Python API
  reference docs
* "search the python docs"

Path: `//docs/agents/python/AGENTS.md`

### security

Triggers:

* "add a security note to MySymbol in my_file.h"

Guards:

* "add a comment to MySymbol"
* "analyze this security note"

Path: `//docs/agents/security/AGENTS.md`

### bulletin

Triggers:

* "create a security bulletin"
* "update the security bulletin"

Guards:

* "what CL fixed b/8675309"
* "search the security bulletins"

Path: `//docs/agents/bulletin/AGENTS.md`
