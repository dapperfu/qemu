# e200 / VLE fork of QEMU

This checkout is a fork of QEMU that emulates the NXP e200 cores (PowerPC
Book E and VLE) and the DEVKIT-MPC5744P board, developed on Linux. It runs the
images that the e200/VLE fork of LLVM (`/tun/projects/llvm-project`) builds,
so that they can be tested without the board and compared with it. It is
maintained apart from upstream QEMU and kept current with it. It should read
as upstream QEMU does: same coding style, same commit style, same test
discipline.

These rules replace the earlier CLAUDE.md, which asked for a Prompt/Technical
details block, a tool-tagged git author, one file per commit and a merge of
upstream before every commit. None of that applies any more.

## This fork is never sent upstream

QEMU does not accept AI-generated contributions (`AGENTS.md`,
`docs/devel/code-provenance.rst`). Work done here with an agent stays in this
fork. Do not prepare patches for qemu-devel from it, do not suggest sending
it upstream, and do not add a `Signed-off-by:` line: that line is a person's
certification under the Developer Certificate of Origin, and these commits do
not ask for one.

The commits are still written to upstream's standard, so that the history is
as easy to read, bisect and rebase as upstream's own.

## human.md is for people only

`human.md` at the top of this checkout is a space for a person to write
commentary without agent text over everything. Never edit, create, touch,
rename, move or delete it, under any circumstances. Do not read it unless a
person asks you to. Stage or commit it only when a person explicitly asks,
and never as part of a cleanup, format or rewrite. Otherwise leave it out of
every commit and of any list of files to change.

## Two kinds of commit

Keep them apart. One commit is one kind, never both.

- **Code commits** change QEMU itself (`target/ppc/`, `hw/`, `include/`,
  `tests/`, `docs/`, the build files). They are written as if for review on
  qemu-devel.
- **Fork-only commits** change only `reference/` and `plans/`. Their subject
  starts with `eabivle:`.

When a change needs both, for example a generator in `plans/tools` and the
file it generates, make two commits.

All commit messages shall match existing QEMU human authors' temperament and
verbosity. The commit messages should sound very human.

## Author

Commits are authored as `jed <jed@5700G.local>`. Do not put the tool or the
model in `user.name`; the `Assisted-by:` trailer carries that. If
`git config user.name` still shows a tool-tagged name, set it to `jed`.


## Staying current with upstream

- Do not merge upstream `master` into a branch as part of committing. Syncing
  is a separate step, done when asked.
- To sync the curated branch: fetch `upstream`, tag the current tip
  (`eabivle/base-YYYYMMDD`), rebase the stack onto `upstream/master`,
  rebuild, run the PowerPC tests, then ask before force-pushing.

- QEMU coding style (`docs/devel/style.rst`) and the existing layout of each
  subsystem: CPU and decoder work in `target/ppc/`, device models under
  `hw/<class>/` with their headers in `include/hw/`, the board in `hw/ppc/`.
- Run `scripts/checkpatch.pl` on each commit before committing it.
- New behaviour comes with a test: a qtest in `tests/qtest/` for a device
  model, a guest program in `tests/e200/` for CPU and instruction behaviour.
- Build the `ppc-softmmu` target and run its tests before committing:
  `make check-qtest-ppc` in the build directory, and
  `make -C tests/e200 check check-devkit` (see `tests/e200/Makefile` for the
  `LLVM_TOOLCHAIN_DIR` and `QEMU` settings).
- Say in the header comment of each new file that it belongs to the e200
  fork and is not an upstream QEMU file.

## Upstream Commit Conventions and Rule Precedence

All Git commit practices not explicitly overridden by this `CLAUDE.md` SHALL follow the official QEMU project contribution and commit message conventions.

Authoritative references:

- https://www.qemu.org/docs/master/devel/submitting-a-patch.html
- https://www.qemu.org/docs/master/devel/code-provenance.html
- https://www.qemu.org/docs/master/devel/style.html

### Rule Precedence

Apply the following order of precedence:

1. Explicit repository-specific requirements in `CLAUDE.md`.
2. Functional safety, atomicity, and engineering traceability requirements established in this repository.
3. Upstream QEMU commit message and contribution conventions.

Where no explicit override exists, QEMU conventions SHALL govern.

LLVM source code SHALL continue to follow idiomatic LLVM coding conventions. QEMU conventions govern Git commit practices, not LLVM source code formatting.

### Commit Message Header

Use the QEMU subsystem-prefixed subject format:

```text
subsystem: Imperative description of the change
```

The subject SHALL:

- Identify the affected subsystem.
- Use imperative language.
- Describe exactly one engineering change.
- Be concise and technically descriptive.
- Omit trailing punctuation.
- Target a maximum length of 72 characters.

Commit message body lines SHALL not exceed 76 characters, except where wrapping would corrupt an exact reference filename, path, identifier, or other machine-readable information.

### Example Commit Headers

```text
target/ppc: Document e200z6 opcode encoding
target/ppc: Document e200z4 instruction latency
target/ppc: Reference e200z6RMAD instruction restriction
target/ppc: Implement e200z759n3 instruction
target/ppc: Correct VLE operand encoding
target/ppc: Document MPC5744P core mapping
```

These are illustrative subsystem prefixes. Use the actual affected subsystem and established repository conventions.

Do not introduce bracketed scope prefixes when a QEMU-style subsystem prefix adequately identifies the change, unless explicitly required elsewhere in `CLAUDE.md`.

### Commit Message Body

The commit message SHALL explain what changed, why the change was necessary, and the engineering justification for the change.

The previously established functional safety reference, requirements, applicability, errata, verification, and engineering assessment fields remain mandatory.

Prefer the manufacturer's reference part number. Fall back to the exact PDF filename when a reference part number is unavailable.

### Commit Trailers

Follow QEMU conventions for Git trailers where applicable:

```text
Fixes: <minimum 12-character SHA> ("Original commit subject")
Reported-by: <Name and email>
Suggested-by: <Name and email>
Reviewed-by: <Name and email>
Tested-by: <Name and email>
Acked-by: <Name and email>
Signed-off-by: <Name and email>
```

Include only applicable and factually substantiated trailers.

A `Signed-off-by` SHALL represent an authorized Developer Certificate of Origin attestation.

Never fabricate contributor identities, review approval, test execution, or sign-offs.

### Repository-Specific Overrides

The following requirements SHALL take precedence over any upstream convention permitting broader commit scope:

- One independently meaningful engineering change per commit.
- One opcode implementation per commit.
- One architectural assertion per documentation comment.
- Exactly one comment modification per documentation-only commit.
- No unrelated source code or formatting changes.
- Complete engineering reference traceability.
- Applicable ISO 26262 ASIL-D and IEC 61508 SIL 4 qualification evidence.
- Preservation of individual commit history.
- No squash merging of atomic engineering commits.
- No concealment of commits through `.git-blame-ignore-revs`.

Git history SHALL remain a permanent, auditable record of individual engineering decisions.

## Agentic Token Accounting

Every AI-assisted Git commit SHALL include a `Tokens:` trailer as the final line of the commit message.

```text
Tokens: <estimated total tokens>
```

The reported token count SHALL represent the estimated total number of tokens consumed to produce that individual commit, including:

- Source code inspection and analysis.
- Reference material retrieval and interpretation.
- Requirements analysis.
- Engineering reasoning.
- Source code or comment generation.
- Verification and test analysis.
- Error correction and unsuccessful attempts associated with the change.
- Tool calls and associated tool output.
- Commit message generation.

Both input and output tokens SHALL be included, including reasoning tokens where available.

### Accounting Rules

- Token counts SHALL be specific to the individual commit.
- Do not report cumulative session or project token consumption.
- Reset the per-commit accounting boundary after each completed commit.
- Include failed attempts that contributed to the final committed change.
- Apportion shared context and reference material analysis reasonably without double-counting.
- Prefer measured token usage when available.
- Otherwise, provide a good-faith engineering estimate.
- Do not fabricate measurement precision.
- Report tokens as a non-negative integer without commas, decimal points, or unit suffixes.

### Commit Trailer Placement

The `Tokens:` trailer SHALL appear after all other commit trailers, including `Signed-off-by:`.

```text
Atomicity: One comment change
Reference-Status: SINGLE_VERIFIED
Change-Impact: Documentation only
Safety-Target: ASIL-D/SIL-4
Signed-off-by: <Authorized contributor>
Tokens: 4250
```

No additional content SHALL appear after the `Tokens:` trailer.

The token count is an engineering productivity and resource consumption metric. It does not constitute evidence of implementation correctness, independent verification, or functional safety compliance.

This requirement explicitly extends the upstream QEMU commit message conventions.

All existing atomicity, reference traceability, verification, provenance, and functional safety requirements remain applicable.
