.. _module-pw_ghish-project-setup:
.. _module-pw_ghish-project-integration:

=============
Project setup
=============
.. pigweed-module-subpage::
   :name: pw_ghish

.. warning::

   **NOT READY FOR EXTERNAL PROJECTS**: ``pw_ghish`` is currently
   **experimental for upstream Pigweed** and is **not ready for adoption
   outside Pigweed yet**. Several Pigweed-specific assumptions still exist in
   the codebase while multi-project abstractions are being completed. See
   :ref:`module-pw_ghish-roadmap` for current status and planned work to
   decouple project policies.

This page documents the build targets, repository wrapper pattern, and
2-file TOML configuration used to configure ``ghish`` for Gerrit and LUCI
repositories.

.. note::

   Looking to configure your personal AI coding assistant (Antigravity/Jetski,
   Claude Code, Codex, Cursor, or OpenCode) or install local pre-run tool
   hooks? See :ref:`module-pw_ghish-agent-setup`.

-------------------------------
Building and distributing ghish
-------------------------------
``ghish`` is written in standard Go without external C library dependencies.
It can be built and distributed using Bazel, Go toolchains, or pre-built binary
packages.

Building with Bazel
===================
If your project uses Bazel, compile the binary target directly:

.. code-block:: console

   $ bazelisk build //pw_ghish:ghish

The compiled executable is placed in ``bazel-bin/pw_ghish/ghish_/ghish``.

Building with standard Go
=========================
You can compile and install ``ghish`` using the Go toolchain:

.. code-block:: console

   # Compile binary from source:
   $ go build -o ghish ./pw_ghish/cmd/main.go

   # Or install directly into $GOPATH/bin:
   $ go install pigweed.dev/pw_ghish/cmd@latest

Distributing via CIPD (``pw_env_setup``)
========================================
Pigweed publishes pre-built ``ghish`` binaries to CIPD under
`pigweed/ghish/${platform} <https://chrome-infra-packages.appspot.com/p/pigweed/ghish>`_
(currently ``linux-amd64`` and ``mac-arm64``) and includes the package in
``pw_env_setup/py/pw_env_setup/cipd_setup/pigweed.json`` (which is included by
``default.json``).

For downstream projects using ``pw_env_setup`` (such as GN or CMake projects
that run ``source bootstrap.sh``), the CIPD pre-built binary is automatically
downloaded into ``environment/cipd/packages/pigweed/ghish`` and updated
whenever the Pigweed submodule rolls. Projects with custom CIPD manifests can
also add the package directly:

.. code-block:: json

   {
     "path": "pigweed/ghish/${platform}",
     "platforms": [
       "linux-amd64",
       "mac-arm64"
     ],
     "tags": [
       "git_revision:57b4f2eff500996a9a2f5a9c1e4b6b75539293e1"
     ]
   }

-----------------------------
Creating a repository wrapper
-----------------------------
Rather than requiring every developer and AI coding agent to manually install
and update a global binary, we recommend placing a wrapper script or symlink
named ``gh`` at the root of your repository (``./gh``).

Why use a repository wrapper?
=============================
1. **No global installation step**: Contributors and coding agents can run
   ``./gh pr list`` or ``./gh pr status`` directly from a checkout.
2. **Zero Bazel overhead for GN/CMake projects**: When backed by the CIPD
   pre-built package, ``./gh`` executes directly from
   ``environment/cipd/packages/`` without invoking Bazel or downloading a Go
   toolchain.
3. **Automatic updates**: Both the CIPD pre-built pin in ``pigweed.json`` and
   the ``pigweed/gh`` script roll automatically with Pigweed (and projects that
   check in a standalone ``./gh`` wrapper script can request an automated LUCI
   roller to keep it current).
4. **Standard CLI entry point**: Coding agents can invoke ``./gh`` from the
   checkout root using standard GitHub CLI subcommands even in non-interactive
   subshells where ``activate.sh`` has not been sourced.

Option A: Symlinking ``pigweed/gh`` (submodule projects)
========================================================
If your project includes Pigweed as a Git submodule (e.g. at ``pigweed/`` or
``third_party/pigweed/``) and initializes it during checkout, you can symlink
``./gh`` directly to ``pigweed/gh``:

.. code-block:: console

   $ ln -s pigweed/gh gh

``pigweed/gh`` resolves symlinks via ``readlink -f``, sets
``BUILD_WORKSPACE_DIRECTORY`` to the caller's superproject root (so
``.ghish.toml`` and Git operations target your project rather than the
``pigweed/`` submodule), and automatically prefers the CIPD pre-built binary in
``environment/cipd/packages/`` when invoked from a downstream repository.

Option B: Standalone CIPD-first ``./gh`` wrapper script
=======================================================
If ``pigweed/`` is an optional submodule or your repository uses ``pw_env_setup``
without always initializing ``pigweed/`` in shallow checkouts, check in a small
CIPD-first wrapper script at ``./gh`` that executes the CIPD pre-built binary
and falls back to ``pigweed/gh``:

.. code-block:: bash

   #!/bin/bash
   set -e

   _REPO_ROOT="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")"

   for _LUCI_DIR in \
     "${PW_ENVIRONMENT_ROOT:-}/cipd/packages/luci" \
     "${_REPO_ROOT}/environment/cipd/packages/luci" \
     "${_REPO_ROOT}/pigweed/environment/cipd/packages/luci"; do
     if [ -n "$_LUCI_DIR" ] && [ -d "$_LUCI_DIR" ]; then
       export PATH="${_LUCI_DIR}:${PATH}"
       break
     fi
   done

   export BUILD_WORKSPACE_DIRECTORY="${BUILD_WORKSPACE_DIRECTORY:-${_REPO_ROOT}}"
   export BUILD_WORKING_DIRECTORY="${PWD}"

   if [ -z "${GHISH_FORCE_BUILD:-}" ]; then
     for _CANDIDATE in \
       "${GHISH_BIN:-}" \
       "${PW_ENVIRONMENT_ROOT:-}/cipd/packages/pigweed/ghish" \
       "${_REPO_ROOT}/environment/cipd/packages/pigweed/ghish" \
       "$(command -v ghish 2>/dev/null || true)"; do
       if [ -n "$_CANDIDATE" ] && [ -f "$_CANDIDATE" ] && [ -x "$_CANDIDATE" ]; then
         exec "$_CANDIDATE" "$@"
       fi
     done
   fi

   if [ -f "${_REPO_ROOT}/pigweed/gh" ] && [ -x "${_REPO_ROOT}/pigweed/gh" ]; then
     exec "${_REPO_ROOT}/pigweed/gh" "$@"
   fi

   echo "Error: ghish binary not found. Run 'source bootstrap.sh' first." >&2
   exit 1

Option C: Copying ``pigweed/gh`` (no Pigweed checkout or environment)
=====================================================================
If your repository does not include Pigweed and does not use ``pw_env_setup``,
copy ``pigweed/gh`` to the root of your repository. The only requirement is
that the `cipd <https://chromium.googlesource.com/infra/luci/luci-go/+/HEAD/cipd/>`_
client is on ``PATH``.

When ``./gh`` cannot find a bootstrapped CIPD binary and cannot build from
source (because there are no Pigweed Bazel build files next to it or
``bazelisk`` is not installed), it uses ``cipd ensure`` to fetch
``pigweed/ghish/${platform}`` into a per-user cache and runs it from there. The
package is re-resolved at most once a day, and the cached binary is used if
CIPD is unreachable. The following environment variable controls this:

* ``GHISH_CIPD_VERSION``: CIPD version to fetch (a ref such as ``latest``, or
  a tag such as ``git_revision:<sha>``). Defaults to ``latest``.

------------------------------------------------
Sharing Agent Skills & Hooks in Downstream Repos
------------------------------------------------
To give AI coding agents (Antigravity/Jetski, Gemini CLI, Claude Code) the
``ghish`` skill in a downstream repository without copy-pasting or manually
syncing ``SKILL.md``:

1. **Symlink the skill directory into your repository's** ``.agents/skills/``:

   .. code-block:: console

      $ mkdir -p .agents/skills
      $ ln -s ../../pigweed/.agents/skills/ghish .agents/skills/ghish

   Because the symlink points into the ``pigweed/`` submodule, the skill
   instructions automatically stay in sync whenever Pigweed rolls. Projects
   that vendor ``.agents/skills/ghish`` directly instead of symlinking into a
   ``pigweed/`` submodule can also request an automated LUCI roller to keep the
   skill directory current.

2. **Install Git and agent hooks during environment setup** (e.g. in
   ``.agents/setup.sh`` or ``bootstrap.sh``):

   .. code-block:: bash

      if [ -x "$REPO_ROOT/gh" ]; then
        "$REPO_ROOT/gh" hook install --agent=jetski --git >/dev/null 2>&1 || true
      fi

3. **Reference** ``./gh`` **and project-specific commit rules in** ``AGENTS.md``
   **or** ``GEMINI.md`` at your repository root (such as required commit
   trailers and ``./gh pr create`` / ``./gh pr push`` workflows).

.. _module-pw_ghish-config:

----------------------------------------------
Declarative Configuration (TOML Config Layers)
----------------------------------------------
``pw_ghish`` is configured declaratively using two TOML files: per-user
preferences at ``~/.config/ghish/config.toml`` and checked-in repository
configuration at ``<repo-root>/.ghish.toml``.

Resolution & precedence rules
=============================

Discovery and merge order
-------------------------
``pw_ghish`` loads and merges configuration in the following order (later
sources override earlier ones):

1. **Built-in defaults** (``DefaultProjectConfig()``).
2. **User configuration** at ``~/.config/ghish/config.toml`` (or
   ``$XDG_CONFIG_HOME/ghish/config.toml``). Accepts ``user``-scoped keys
   (``auth.mode``, ``worktree.ide_sync``) and ``both``-scoped keys
   (``gerrit.shortlinks``); rejects ``repo``-scoped keys so personal config
   cannot hijack Git auto-detection across repositories.
3. **Repository configuration** at ``<repo-root>/.ghish.toml`` (repo root only;
   accepts ``repo``-scoped and ``both``-scoped keys, rejects ``user``-scoped
   keys).
4. **Explicit CLI flags** (such as ``--host``, ``--auth-mode``, ``--base``,
   ``--project``, ``--all-projects``, ``--all``, and ``--component`` / ``-C``).

Merge semantics across layers:

* **Scalar and array keys** set in a file replace the built-in default.
* **Map tables** (``[gerrit.shortlinks]``) merge entries across user and
  repository files, with ``.ghish.toml`` overriding identical prefixes.

Validation behavior
-------------------
Configuration files are validated as they are loaded:

* **Syntax and type errors**: Malformed TOML or mismatched value types fail fast
  with the file path and error (including ``:<line>:`` for syntax errors).
* **Scope enforcement**: Setting a ``user``-scoped key in ``.ghish.toml`` or a
  ``repo``-scoped key in ``~/.config/ghish/config.toml`` fails fast.
* **Invalid values**: Invalid ``gerrit.remote`` names, unsupported enum
  values (``gerrit.submodule_policy``, ``ci.providers``), invalid
  ``issue.host`` values, empty ``gerrit.shortlinks`` prefixes/hosts, or
  negative ``issue.default_component`` fail fast.
  (``auth.mode`` is validated during auth resolution instead so
  ``--auth-mode=<mode>`` can override an invalid TOML value.)
* **Unknown keys**: Unrecognized keys are emitted once per invocation as
  warnings on stderr (``<file>: ignoring unknown config key "<key>"``)
  rather than aborting execution.

Section & key reference
=======================

``[auth]`` section
------------------
User-scoped authentication settings (allowed in ``~/.config/ghish/config.toml``;
rejected in checked-in ``.ghish.toml``).

.. list-table::
   :header-rows: 1
   :widths: 18 10 12 10 22 28

   * - Key
     - Type
     - Default
     - Scope
     - Allowed Values
     - Behavior
   * - ``mode``
     - ``string``
     - ``"auto"``
     - ``user``
     - ``"auto"``, ``"googler"``, ``"community"``, ``"none"``
     - Selects the authentication policy when ``--auth-mode`` is not passed on
       the CLI.

``[gerrit]`` section
--------------------
Configures Gerrit host discovery, Git remote/branch resolution, submodule
safety policies, and topic restrictions.

.. list-table::
   :header-rows: 1
   :widths: 18 10 12 10 22 28

   * - Key
     - Type
     - Default
     - Scope
     - Allowed Values
     - Behavior
   * - ``host``
     - ``string``
     - ``""`` *(auto)*
     - ``repo``
     - Gerrit hostname or URL
     - Default Gerrit review server hostname when ``--host`` is not passed on
       the CLI.
   * - ``project``
     - ``string``
     - ``""`` *(auto)*
     - ``repo``
     - Gerrit project path (e.g. ``"pigweed/pigweed"``)
     - Gerrit project identifier used for change URLs and default ``gh pr list``
       query scoping.
   * - ``remote``
     - ``string``
     - ``""`` *(cascade)*
     - ``repo``
     - Git remote name (e.g. ``"origin"``, ``"goog"``, ``"aosp"``, ``"partner"``)
     - Git remote used for ``git fetch`` and ``git push``. See
       `Remote resolution cascade`_ below.
   * - ``default_branch``
     - ``string``
     - ``""`` *(cascade ->* ``"main"`` *)*
     - ``repo``
     - Branch name (e.g. ``"main"``, ``"dev"``)
     - Default upstream target branch for ``refs/for/<branch>`` pushes, rebases,
       and ``gh sense``. See `Default branch resolution cascade`_ below.
   * - ``submodule_policy``
     - ``string``
     - ``"allow"``
     - ``repo``
     - ``"allow"``, ``"warn-unpushed"``, ``"require-pushed"``,
       ``"forbid-manual-rolls"``
     - Pre-push safety policy for gitlink (``mode 160000``) submodule changes.
       See `Submodule policies & No-Submodule-Changes`_ below.
   * - ``forbid_topics``
     - ``bool``
     - ``false``
     - ``repo``
     - ``true``, ``false``
     - When ``true``, rejects ``--topic`` and ``-o topic=...`` before pushing
       and blocks ``gh pr edit --topic``. See
       `Topic restrictions & Topics-Not-Supported`_ below.

Remote resolution cascade
^^^^^^^^^^^^^^^^^^^^^^^^^
When resolving which Git remote to query or push to, ``pw_ghish`` evaluates the
following cascade in priority order:

1. ``gerrit.remote`` from ``.ghish.toml``.
2. The active local branch's tracking remote (``git config branch.<cur>.remote``
   or the remote prefix of ``@{u}``).
3. Preferred Gerrit remote names present in ``git remote`` in order:
   ``"origin"``, ``"goog"``, ``"aosp"``, ``"partner"`` (or the first remote
   listed by ``git remote``).
4. Fallback ``"origin"``.

Default branch resolution cascade
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^
When determining the repository's default upstream branch, ``pw_ghish``
evaluates:

1. ``gerrit.default_branch`` from ``.ghish.toml``.
2. The active local branch's tracked upstream merge ref
   (``git config branch.<cur>.merge`` when ``branch.<cur>.remote`` is set and
   the merge target differs from the local branch name).
3. Symbolic ref ``refs/remotes/<remote>/HEAD``.
4. ``git config init.defaultBranch``.
5. Existing local or remote branch refs (``refs/heads/main``,
   ``refs/remotes/<remote>/main``, and legacy default branch refs).
6. Fallback ``"main"``.

When pushing a change with ``gh pr create`` or ``gh pr push``, the target
branch for ``refs/for/<branch>`` is selected in order: (1) explicit
``--base <branch>`` flag, (2) tracked upstream ``@{upstream}``, (3) an existing
remote branch matching the current local branch name, and (4) the resolved
``default_branch``.

Submodule policies & ``No-Submodule-Changes``
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^
``submodule_policy`` inspects all commits being pushed for gitlink
(``mode 160000``) modifications:

* ``"allow"`` *(default)*: Permits submodule gitlink modifications without
  additional checks.
* ``"warn-unpushed"``: Runs ``git -C <submodule> branch -r --contains <sha>``
  for each modified gitlink and prints a non-blocking warning to ``stderr`` if
  the commit is not reachable from any remote branch.
* ``"require-pushed"``: Aborts ``gh pr create`` and ``gh pr push`` if any
  modified submodule gitlink references a commit not present on a remote
  branch, with remediation steps to either revert the gitlink or push/fetch the
  submodule commit first.
* ``"forbid-manual-rolls"``: Aborts ``gh pr create`` and ``gh pr push`` whenever
  any commit modifies a submodule gitlink, printing the exact
  ``git checkout <remote>/<branch> -- <path> && git commit --amend --no-edit``
  command to revert accidental submodule dirtiness.
* **Gerrit submit requirement override**: If an existing Gerrit change reports
  an active ``No-Submodule-Changes`` submit requirement
  (``Status != "NOT_APPLICABLE"``), ``pw_ghish`` automatically enforces
  ``"forbid-manual-rolls"`` even if ``submodule_policy`` is ``"allow"``.

Topic restrictions & ``Topics-Not-Supported``
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^
Setting ``forbid_topics = true`` blocks ``--topic <name>`` and
``-o topic=<name>`` on ``gh pr create``, ``gh pr push``, and ``gh pr edit``
before contacting Gerrit. In addition, even when ``forbid_topics`` is ``false``,
if an existing Gerrit change carries an active ``Topics-Not-Supported`` submit
requirement, ``pw_ghish`` rejects topic assignment and recommends
``gh pr edit --remove-topic`` if a topic is already blocking submission.

``[gerrit.shortlinks]`` section
-------------------------------
Registers custom CL shortlink prefixes accepted by all commands that take a
change target (``gh pr view``, ``gh pr checkout``, ``gh pr diff``,
``gh pr checks``, ``gh run view``, ``gh sense``, ``gh wt use --cl``) and used by
``gh wt list`` when formatting CL status summaries.

.. list-table::
   :header-rows: 1
   :widths: 22 14 14 10 40

   * - Key
     - Type
     - Default
     - Scope
     - Behavior
   * - ``"<prefix>" = "<host>"``
     - ``map[string]string``
     - ``{}`` *(plus built-ins)*
     - ``both`` *(merges user and repo entries)*
     - Maps ``<prefix>/<id>[/<ps>]`` and ``go/<prefix>/<id>`` to ``<host>``.

* **Resolution rules**: Custom prefixes are normalized with a trailing ``/`` and
  sorted longest-prefix-first so multi-segment prefixes (such as ``"acmer/i"``)
  match before shorter prefixes (``"acmer"``). Both numeric change IDs
  (``myrev/12345``, ``myrev/12345/3``) and 41-character Gerrit ``Change-Id``
  hashes (``myrev/I1234...``) are supported, with or without ``go/``,
  ``http(s)://go/``, or ``http(s)://goto.google.com/`` prefixes.
* **Built-in shortlinks**: Always available alongside custom entries:
  ``pwrev/``, ``pwrev.dev/``, ``pwrev/i/``, ``pwrev.dev/i/``, ``fxrev/``,
  ``fxrev.dev/``, ``fxr/``, ``fxrev/i/``, ``fxrev.dev/i/``, ``fxr/i/``,
  ``tqr/``, ``ag/``, ``aosp/``, ``crrev/c/``, ``crrev.com/c/``, ``crrev/i/``,
  and ``crrev.com/i/``.

``[ci]`` section
----------------
Configures CI/CD provider selection, Buildbucket project defaults, orchestrator
subbuild tag filtering, and local presubmit hints.

.. list-table::
   :header-rows: 1
   :widths: 18 10 14 10 20 28

   * - Key
     - Type
     - Default
     - Scope
     - Allowed Values
     - Behavior
   * - ``providers``
     - ``[]string``
     - ``["auto"]``
     - ``repo``
     - ``"auto"``, ``"buildbucket"``, ``"busytown"``
     - Selects CI backend(s) for ``gh pr checks``, ``gh run``, and ``gh sense``.
       See `CI provider modes`_ below.
   * - ``buildbucket_project``
     - ``string``
     - ``""``
     - ``repo``
     - LUCI project name (e.g. ``"pigweed"``)
     - Default LUCI Buildbucket project used by ``gh run list -w`` and
       ``gh run console`` when selectors omit a project prefix. Does not filter
       change-scoped CI commands (``gh pr checks``, ``gh run list <cl>``,
       ``gh run view``, ``gh run rerun``, ``gh sense``), which query Buildbucket
       by Gerrit change across all visible LUCI projects and buckets.
   * - ``hide_tag_filters``
     - ``[]string``
     - ``["hide-in-gerrit:subbuild"]``
     - ``repo``
     - Buildbucket ``"<key>:<value>"`` tags
     - Omits builds matching any listed tag (by default
       ``["hide-in-gerrit:subbuild"]``) from ``gh pr checks``, ``gh run list``,
       ``gh run view``, and ``gh sense`` unless ``--all`` is passed. Set to
       ``[]`` to disable default subbuild hiding.
   * - ``local_presubmit_hint``
     - ``string``
     - ``""``
     - ``repo``
     - Shell command string
     - Project-specific local verification command surfaced in diagnostic hints
       (e.g. ``"./pw presubmit"`` or ``"fx test"``).

CI provider modes
^^^^^^^^^^^^^^^^^
* ``["auto"]`` *(default)*: Queries LUCI Buildbucket by default, and
  automatically activates composite ``BuildbucketProvider`` +
  ``BusytownProvider`` mode when the Gerrit hostname contains ``"android"``,
  when the CL has ``Presubmit-Ready`` or ``Autosubmit`` labels, or when Gerrit
  change messages mention ``TreeHugger`` or ``ci.android.com``.
* ``["buildbucket"]``: Queries LUCI Buildbucket v2 and LogDog only.
* ``["busytown"]``: Queries Android Busytown / TreeHugger (``treetop~`` Gerrit
  checks, ``ci.android.com``, Android Build v3 REST API, and local workstation
  accelerators ``fetch_artifact`` and ``ants_cli``) only.
* ``["buildbucket", "busytown"]``: Explicitly enables dual-stack
  ``CompositeCIProvider`` fan-out across both LUCI Buildbucket and Android
  Busytown, routing build detail queries and ``gh run rerun`` actions to the
  appropriate backend per build ID.

``[issue]`` section
-------------------
Configures Google Issue Tracker (Buganizer) defaults and commit message trailer
templates.

.. list-table::
   :header-rows: 1
   :widths: 18 10 14 10 20 28

   * - Key
     - Type
     - Default
     - Scope
     - Allowed Values
     - Behavior
   * - ``host``
     - ``string``
     - ``"issuetracker.google.com"``
     - ``repo``
     - Hostname (e.g. ``"issues.pigweed.dev"``, ``"issuetracker.google.com"``)
     - Web hostname used when rendering issue URLs.
   * - ``default_component``
     - ``int64``
     - ``0``
     - ``repo``
     - Non-negative integer (e.g. ``1194524``)
     - Fallback Buganizer component ID for ``gh issue list`` and
       ``gh issue create``.
   * - ``trailer_format``
     - ``string``
     - ``"Bug: b/{id}"``
     - ``repo``
     - Template with ``{id}`` or ``<id>`` (e.g. ``"Bug: b/{id}"``,
       ``"Bug: {id}"``, ``"Bug: fxbug.dev/{id}"``, ``"Bug: pwbug.dev/{id}"``)
     - Template used by ``gh issue create --amend``,
       ``gh pr create --bug/--fixed``, and commit trailer normalization. Both
       ``{id}`` and ``<id>`` placeholders expand to the numeric issue ID.

Component resolution cascade
^^^^^^^^^^^^^^^^^^^^^^^^^^^^
``gh issue create`` and ``gh issue list`` resolve the target Buganizer
component ID using a 3-tier cascade:

1. **Explicit CLI flag**: ``--component <id>`` / ``-C <id>`` (or ``-l component:<id>``).
2. **Nearest** ``OWNERS`` **file**: Walks upward from each modified file's
   directory (or ``$PWD``) to the repository root looking for
   ``# COMPONENT: [b/]<id>`` or ``# Buganizer component: [b/]<id>``.
3. **Project config default**: ``[issue] default_component`` in ``.ghish.toml``.

``[worktree]`` section
----------------------
Configures warm Git worktree availability, slot naming, and IDE sync behavior
for ``gh wt`` (``gh worktree``).

.. list-table::
   :header-rows: 1
   :widths: 18 10 14 10 20 28

   * - Key
     - Type
     - Default
     - Scope
     - Allowed Values
     - Behavior
   * - ``enabled``
     - ``bool``
     - ``true``
     - ``repo``
     - ``true``, ``false``
     - Enables or disables ``gh wt`` / ``gh worktree`` subcommands,
       ``gh issue develop --worktree``, and worktree probing in ``gh sense``.
       Set to ``false`` in ``.ghish.toml`` in repositories that manage
       worktrees via a project-specific tool.
   * - ``disabled_hint``
     - ``string``
     - ``""``
     - ``repo``
     - Command or guidance string
     - Optional remediation hint printed when ``worktree.enabled = false``
       (for example, ``"Use 'fx worktree' instead."``).
   * - ``slot_prefix``
     - ``string``
     - ``""`` *(defaults to* ``"pw"`` *)*
     - ``repo``
     - Prefix string
     - Prefix used for physical worktree slot directories in
       ``~/wrk/slots/<prefix>-01..N`` and IDE workspace project names. Trailing
       ``-`` is normalized automatically.
   * - ``ide_sync``
     - ``bool``
     - ``true``
     - ``user``
     - ``true``, ``false``
     - Enables or disables automatic Jetski/Antigravity IDE project file sync.

Per-user configuration
======================
Place personal preferences and cross-repo shortlinks in
``~/.config/ghish/config.toml``:

.. code-block:: toml

   # ~/.config/ghish/config.toml (user-wide preferences)
   [auth]
   mode = "googler"

   [worktree]
   ide_sync = false

   [gerrit.shortlinks]
   "acmerev" = "acme-review.googlesource.com"

Example configurations
======================
Only non-default values need to be specified; Gerrit host/project/remote and
built-in shortlinks (``pwrev``, ``fxrev``, ``ag``, etc.) are auto-detected.

1. LUCI Buildbucket repository
------------------------------
.. code-block:: toml

   # .ghish.toml
   [ci]
   buildbucket_project = "pigweed"
   local_presubmit_hint = "./pw presubmit"

   [issue]
   host = "issues.pigweed.dev"
   default_component = 1194524

2. Android Busytown / superproject repository
---------------------------------------------
.. code-block:: toml

   # .ghish.toml
   [gerrit]
   remote = "goog"
   submodule_policy = "forbid-manual-rolls"
   forbid_topics = true

   [gerrit.shortlinks]
   "acmerev" = "acme-review.googlesource.com"

   [ci]
   providers = ["busytown"]
   local_presubmit_hint = "atest MyProjectTests"

   [issue]
   default_component = 1357924
   trailer_format = "Bug: {id}"

   [worktree]
   slot_prefix = "and"

-----------------------------------
Authentication and Credential Setup
-----------------------------------
``./gh auth status`` checks credentials across Gerrit, LUCI Buildbucket, and
Google Issue Tracker (Buganizer), supporting both ``googler`` (internal +
public builders required) and ``community`` (public builders + ``luci-auth``
or anonymous reads) authentication modes.

For full details on authentication modes and credential lookup order, see
:ref:`module-pw_ghish-auth`.

-----------------------------------
LUCI CI and Buildbucket Integration
-----------------------------------
Projects using LUCI (such as Chromium, Fuchsia, Pigweed, and Android) can use
Buildbucket integration for check inspection and reruns:

pRPC checks querying
====================
``ghish pr checks`` queries ``cr-buildbucket.appspot.com`` via pRPC to fetch
builder statuses, durations, and build URLs.

Terminal log inspection
=======================
``ghish run view --log-failed`` queries Buildbucket step summaries and step
log URLs to retrieve the tail of failed build steps in the terminal:

.. code-block:: console

   # Inspect step execution tree for a specific builder:
   $ ghish run view -j myproject-linux-dbg

   # Print failure summaries and step log snippets for failed builders:
   $ ghish run view --log-failed

Builder reruns
==============
``ghish run rerun`` automatically constructs and executes ``bb add`` commands
using each build's recorded Buildbucket ``<project>/<bucket>/<builder>`` tuple:

.. code-block:: console

   # Rerun all failed builders on the current change:
   $ ghish run rerun --failed

   # Rerun a specific builder:
   $ ghish run rerun -j myproject-linux-dbg

   # Preview the generated bb command without executing:
   $ ghish run rerun --failed --dry-run
