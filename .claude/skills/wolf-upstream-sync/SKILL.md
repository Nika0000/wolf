---
name: wolf-upstream-sync
description: Merge upstream/stable from games-on-whales/wolf into this fork.
disable-model-invocation: true
---

1. Require a clean `git status`. Branch from `stable`: `git switch -c sync/upstream-<date> stable`.
2. `git fetch upstream`, review `git log --oneline HEAD..upstream/stable`, then `git merge upstream/stable`.
3. Resolve conflicts keeping upstream's fixes and these fork choices:
   - session IDs are strings
   - the `WOLF_START_MDNS` toggle
   - fork registry names in workflows and Dockerfiles
   - no config v7 migration
   - the devcontainer render node setting
   - `.claude/` and `CLAUDE.md` stay the fork's
4. Check that `git diff --name-only --diff-filter=U` is empty and no `<<<<<<<` markers remain.
5. API or event types changed: regenerate `spec.json` (step 8 of `.claude/skills/wolf-api-endpoint/SKILL.md`).
6. `bash .claude/scripts/wolf-dev.sh image` if `docker/wolf.Dockerfile` changed, then `... test`.
7. Report each conflict and how it was resolved. Commit and push only when asked.
