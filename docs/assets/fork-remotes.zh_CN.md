<p align="right">
  <strong>简体中文</strong> · <a href="fork-remotes.md">English</a>
</p>

# 分叉远程仓库

这个分支是分叉自有的固件分支，不是 FoloToy 上游仓库的镜像，任何内容都不推送到上游。

## 提交推到哪里

```text
DHLlib/AI-Passport-Firmware   git remote: personal   可读可写（推送目标）
FoloToy/ai-passport（GitHub）  git remote: origin     只读
FoloToy/ai-passport（Gitee）   git remote: gitee      只读
```

- 固件提交只推 `personal`。
- `origin` 和 `gitee` 保留是为了跟踪上游，在本工作区里是只读的。往它们推送属于误操作，不是工作流的一部分。
- 想把改进回流上游，是对 `FoloToy/ai-passport` 开 pull request，而不是从这个分支直接推送。

## 推送保护

`origin` 和 `gitee` 的 push URL 被故意指向一个占位地址，误推会立即失败，不会真的进入上游：

```text
gitee   https://gitee.com/FoloToy/ai-passport.git (fetch)
gitee   DISABLED-folotoy-readonly (push)
origin  https://github.com/FoloToy/ai-passport.git (fetch)
origin  DISABLED-folotoy-readonly (push)
```

被拦截时表现为：

```text
fatal: 'DISABLED-folotoy-readonly' does not appear to be a git repository
```

fetch、`git log origin/main`、与上游对比、开 pull request 都不受影响。只有分叉角色真的改变时才恢复推送地址：

```bash
git remote set-url --push origin https://github.com/FoloToy/ai-passport.git
```

## 分支约定

- `master` 是本分叉的产品线，跟踪 `personal/master`。
- `main` 跟 FoloToy 基线保持一致。
- 短期 `feat/*`、`fix/*` 分支从 `master` 切出、合回 `master`，随后在本地和 `personal` 上一起删除。
