# Recommended main-branch ruleset

After CI has completed successfully, configure this manually in GitHub:

- Require pull requests and conversation resolution.
- Use zero required approvals while there is one maintainer.
- Require `Core Build & Tests (Windows)`, `C++ Format`, `PowerShell Syntax` and `Public Installer Policy`.
- Keep the Linux core job advisory. The sanitizer jobs run on every pull request; review their results before
  merging, even though they are not required checks.
- Block force pushes and restrict branch deletion.
- Initially allow administrators to bypass only through pull requests.

Renaming a required job breaks the ruleset until the new name is added, so keep the job display names stable.

This repository does not configure or change its own ruleset.
