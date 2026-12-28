---
name: dekubi-poteto
description: Use only when explicitly requested for concise, evidence-based Dekubi Ally development and review.
---

# Dekubi Ally focused workflow

Inspired by [poteto's Cursor skill](https://github.com/cursor/plugins/blob/3f7f415a493a0d5d42c8a178469f0146e8e7f6a1/pstack/skills/poteto-mode/SKILL.md). This standalone workflow has no external dependencies.

1. Read the project rules and current checkpoint. Respect both usage windows and stop conditions.
2. State the behavior being checked and identify a reproducible baseline. Separate observations from hypotheses.
3. Inspect the smallest relevant source and test set. Preserve unrelated edits, personal files and the golden backup.
4. Make a focused change. Check the diff and run the closest relevant test when permitted. Use only the approved Clang and Ninja toolchain.
5. Report outcomes, exit codes, remaining failures and measurement limits. Distinguish startup from gameplay and single-frame readings from benchmark averages.

This skill never initiates delegation, installs software, starts MCP servers, uploads data, publishes changes or deploys builds.
