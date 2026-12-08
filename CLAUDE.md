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

## Branches

- `e200-vle-mpc5744p` is the working branch. It tracks `origin`.
- `master` follows upstream QEMU's `master`.
- A curated branch, `eabivle/master`, is a linear stack of commits on top of
  upstream `master`. If it does not exist yet, commits on the working branch
  follow the same rules, so they can be moved to it unchanged.
- Remotes: `origin` is the fork. Upstream is `qemu-project/qemu`; add it as
  `upstream` when it is needed.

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

## Commit messages

Follow `docs/devel/submitting-a-patch.rst`. In short:

- Subject: `area: Summary`, with the prefix upstream uses for that area, the
  way `git log --oneline -- <path>` shows it: `target/ppc:`, `hw/ppc:`,
  `hw/ppc/mpc5744p:`, `hw/char/mpc5744p_linflexd:`, `tests/qtest:`,
  `docs/system/ppc:`; `eabivle:` for fork-only commits. No trailing period.
- Blank line, then the reason for the change in prose: what was wrong or
  missing, and which manual says what the right behaviour is. Cite the manual
  by its short name and the section, table or page, for example
  `VLEPEM Table B-3` or `MPC5744PRM Table 52-3`. The short names are listed in
  `reference/README.md` of the LLVM fork.
- An optional list of the changes, one `- ` item each, including the tests.
- Wrap at 72 columns.
- Trailers, after a blank line:
  - `Reference: reference/<file>.pdf`, one line for each manual the commit
    rests on. Leave it out when the commit rests on none.
  - `Assisted-by: Claude (Anthropic)`, the disclosure of AI assistance.
  - `Tokens: <tokens>`, an estimate of exactly how many tokens were used for
    everything in the commit.
- Do not add a `Prompt:`, `Context:`, `Justification:` or
  `Technical details:` block, a `-----` separator, a `Co-Authored-By:` or
  `Signed-off-by:` line, or references to sessions, plan milestones or the
  conversation. Do not cite the hash of a commit that is not upstream.

Example:

```
hw/net/can/mpc5744p_flexcan: Reset the receive masks to all ones

RXMGMASK, RX14MASK and RX15MASK came out of reset as 0, so a receive
buffer accepted every identifier until the firmware wrote the masks.
The manual gives 0xFFFFFFFF as their reset value (MPC5744PRM ch. 37),
which makes a buffer compare every identifier bit.

- Reset the three masks to 0xFFFFFFFF
- Check the reset values in the FlexCAN qtest

Reference: reference/MPC5744PRM-cankao.pdf
Assisted-by: Claude (Anthropic)
Tokens: <tokens>
```

Pass the message with `git commit -F -` and a heredoc so that the blank lines
survive.

## What goes in one commit

- One logical change per commit, small enough to review, as upstream expects.
  That is not one file per commit: a device model lands with its header, its
  build and Kconfig entries and its test together.
- Every code commit builds and keeps the tests passing, so the branch can be
  bisected. A test update that a change makes necessary goes in the same
  commit as the change.
- Formatting fixes and follow-up corrections to a commit that is not pushed
  yet are folded into it, not added as a new commit.
- Unrelated cleanups get their own commit.
- `<tokens>` should be an estimation of exactly how many tokens were used for
  everything in the commit.
- Commits should be atomic enough that token tracking per file is easy to do
  by parsing `git log`.

## Author

Commits are authored as `jed <jed@5700G.local>`. Do not put the tool or the
model in `user.name`; the `Assisted-by:` trailer carries that. If
`git config user.name` still shows a tool-tagged name, set it to `jed`.

## When to commit and push

- Commit only when a person explicitly asks for a commit. Finished work is
  left in the working tree until then, so nothing is committed on your own
  initiative, however complete the work looks.
- When asked to commit, Claude writes the commit message itself. Read what
  the person wrote in the request, and what they were trying to get done,
  and write the subject and body to say that intent, following the rules
  above. Their words are the source for the reason in the body; do not
  invent a reason they did not give or imply.
- Several sessions may share this checkout. Commit only your own files, with
  explicit paths (`git commit -F - -- <paths>`), and never stash, reset or
  check out over the shared tree. Use a worktree for anything that needs a
  clean tree.
- Push a branch that already tracks a remote branch after committing to it.
  Ask before the first push of a new branch and before any force-push.

## Staying current with upstream

- Do not merge upstream `master` into a branch as part of committing. Syncing
  is a separate step, done when asked.
- To sync the curated branch: fetch `upstream`, tag the current tip
  (`eabivle/base-YYYYMMDD`), rebase the stack onto `upstream/master`,
  rebuild, run the PowerPC tests, then ask before force-pushing.

## Reference material

- The manuals are the source for every instruction encoding, register
  layout, reset value, access size and timing that the emulator models. Cite
  them in code comments and tests as well as in commit messages.
- The manuals and the index of their short names are kept in `reference/` of
  the LLVM fork. The `reference/` directory here is a local, untracked copy
  of the same files; a `Reference:` trailer names a file by that path.
- The plan for this work is `plans/qemu-mpc5744p.md`, here and in the LLVM
  fork. `reference/` and `plans/` are specific to this fork.
- The DEVKIT-MPC5744P board is what the emulator is checked against. Where
  the board and a manual disagree, say so in the commit message and model
  the board.
- Test images are built with the LLVM fork's clang, lld and compiler-rt
  only. The NXP GNU tools are an oracle to compare against, never a source,
  and never part of the build.

## Code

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
