# Keeping the e200 fork current with upstream QEMU

These are the rules for the person who rebases this fork onto upstream QEMU
and cherry-picks commits into it. They are for a human. The coding agents
that work in this checkout follow `CLAUDE.md` and do not rebase, cherry-pick
from upstream or force-push on their own; that work is yours.

Upstream's main branch is called `master`. `<branch>` below is the fork
branch you are syncing: `eabivle/master` once it exists, `e200-vle-mpc5744p`
until then.

## What you are responsible for

- The fork branch is a straight line of our commits on top of an upstream
  commit. No merge commits, ever.
- Every commit on it builds and passes the tests, before and after a sync.
- Nothing from this fork goes to qemu-devel. QEMU does not accept
  AI-assisted contributions (`docs/devel/code-provenance.rst`), and most of
  this fork is AI-assisted. Do not send patches from it, and do not add your
  `Signed-off-by:` to a commit that carries `Assisted-by:`.

## One-time setup

```
git remote add upstream https://gitlab.com/qemu-project/qemu.git
git config rerere.enabled true
git config user.name jed
git config user.email jed@5700G.local
```

`rerere` remembers how you resolved a conflict, so the same conflict does
not have to be solved twice.

## Rebasing onto upstream

Do this on a schedule you can keep: after each upstream release, and in
between when the fork needs something upstream has added. Prefer a release
tag or a commit that upstream CI passed over whatever `master` is today, and
avoid rebasing during upstream's freeze unless there is a reason.

1. Make sure nobody else is working in the checkout: `git status` is clean
   and no agent session is in the middle of a change. Do the rebase in a
   worktree of its own if you are not sure.
2. Fetch: `git fetch upstream --tags`.
3. Tag where you are, so the old history stays reachable:
   `git tag eabivle/base-YYYYMMDD <branch>`.
4. Rebase: `git rebase upstream/master` (or onto the release tag).
5. Resolve conflicts by the rules below.
6. Check the result (next section).
7. Publish with `git push --force-with-lease origin <branch>` and push the
   tag. Never use a plain `--force`. Tell anyone with a checkout that the
   branch moved.

### Resolving conflicts

- Fix a conflict inside the commit where it happens. Do not finish the
  rebase and add a "fix build after rebase" commit on top.
- When upstream renamed or changed an API that our code uses, change our
  code in the first of our commits that uses it, so that every commit still
  builds.
- Keep a resolution to the minimum that makes the commit correct again. If
  upstream's change calls for real rework of our code, finish the rebase
  with the minimal fix and do the rework as a new commit afterwards.
- Leave the commit message alone unless what the commit does has changed. If
  it has, update the text to match.
- If upstream has taken over something we carry, such as a fix we made to
  shared `target/ppc` code, drop our commit instead of keeping an empty or
  duplicate one.
- Do not reorder, squash or split commits during a sync. History cleanup is
  a separate job, done on its own so that it can be checked on its own.
- If you cannot tell which side of a conflict is right, stop
  (`git rebase --abort` loses nothing) and ask. The manuals in `reference/`
  decide questions about the hardware; upstream decides questions about
  QEMU's own interfaces.

### Checking the result

- Compare the old and new stacks commit by commit:
  `git range-diff eabivle/base-YYYYMMDD~N..eabivle/base-YYYYMMDD upstream/master..<branch>`,
  with `N` the number of our commits. Each difference should be a conflict
  you resolved on purpose.
- Build `ppc-softmmu` and run the tests on the tip: `make check-qtest-ppc`
  in `build-e200` and `make -C tests/e200 check check-devkit`.
- After a sync with conflicts, also check that each commit builds:
  `git rebase --exec 'make -C build-e200 -j16' upstream/master`.
- If a test fails only because upstream changed behaviour, fix it in the
  commit that added the test.

Do not publish a branch that fails these checks. The tag from step 3 is the
way back.

## Cherry-picking

### From upstream into the fork

Use this when the fork needs an upstream fix before the next sync.

- Pick with `git cherry-pick -x <hash>`. The `-x` records the upstream hash
  in the message; that is what marks the commit as upstream's and not ours.
- Leave the message, author and `Signed-off-by:` lines exactly as upstream
  has them. Do not add our trailers.
- Put these commits at the bottom of the stack, below all of ours.
- At the next rebase git drops them by itself once the base contains them.
  Check with `git cherry upstream/master <branch>` that none is left over.
- Pick whole commits only. If a fix depends on other upstream commits, pick
  those too or wait for the sync.

### From the working branch onto the curated branch

- Pick without `-x`. A hash from another fork branch means nothing to a
  reader and is not to be cited.
- Before picking, make the commit follow `CLAUDE.md`: subject prefix,
  reason in prose, `Reference:`, `Assisted-by:` and `Tokens:` trailers, and
  code kept apart from `reference/` and `plans/` changes. Split a commit that
  mixes the two.
- Pick in the order the commits were written, and build after each one.

### From the fork to upstream

Never. See "What you are responsible for".

## Commits you write yourself

A commit you wrote entirely by hand follows the same message rules, without
the `Assisted-by:` and `Tokens:` trailers. It still stays in the fork unless
you prepare it for upstream separately, from a clean upstream checkout, with
none of the fork's AI-assisted code in it or under it.
