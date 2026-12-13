<p align="right">
  <a href="fork-remotes.zh_CN.md">简体中文</a> · <strong>English</strong>
</p>

# Fork Remotes

This branch is fork-owned firmware. It is **not** a mirror of FoloToy's upstream
repositories, and nothing here is pushed to them.

## Where commits go

```text
DHLlib/AI-Passport-Firmware   git remote: personal   read + write (push here)
FoloToy/ai-passport (GitHub)  git remote: origin     fetch only
FoloToy/ai-passport (Gitee)   git remote: gitee      fetch only
```

- Push firmware commits to `personal` only.
- `origin` and `gitee` exist so the fork can still follow upstream; they are
  read-only from this checkout. A push to either is a mistake, not a workflow.
- Sending an improvement upstream is a pull request against
  `FoloToy/ai-passport`, not a push from this branch.

## Push guard

The push URLs of `origin` and `gitee` are intentionally pointed at a placeholder
so an accidental push fails immediately instead of landing in upstream:

```text
gitee   https://gitee.com/FoloToy/ai-passport.git (fetch)
gitee   DISABLED-folotoy-readonly (push)
origin  https://github.com/FoloToy/ai-passport.git (fetch)
origin  DISABLED-folotoy-readonly (push)
```

A guarded push fails with:

```text
fatal: 'DISABLED-folotoy-readonly' does not appear to be a git repository
```

Fetch, `git log origin/main`, diffing against upstream, and pull requests are
unaffected. Restore a push URL only if the fork's role genuinely changes:

```bash
git remote set-url --push origin https://github.com/FoloToy/ai-passport.git
```

## Branch expectations

- `master` is this fork's product line; it tracks `personal/master`.
- `main` follows FoloToy's baseline and stays upstream-aligned.
- Short-lived `feat/*` and `fix/*` branches branch off and merge back into
  `master`, then get deleted locally and on `personal`.
