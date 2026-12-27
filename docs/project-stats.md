# Project statistics and badges

The [statistics workflow](../.github/workflows/project-stats.yml) publishes a single snapshot on
`project-stats`. It contains `stats.json` and five self-contained SVGs named `downloads.svg`, `preview.svg`,
`stars.svg`, `platform.svg` and `license.svg`. The native CI badge stays separate. The generator, tests and
snapshot stay outside both plugin packages.

## Local checks

Use Python 3.10 or newer and Git. From the repository root, run the offline fixtures and generate a sample in
a new directory. On Windows, substitute `py -3` for `python3`.

```sh
python3 -B -m unittest discover -s scripts -p test_project_stats.py -v
python3 -B scripts/project_stats.py out/stats-sample
```

The generator reads only public repository and release metadata from GitHub's REST API. The workflow supplies
a read-only `GITHUB_TOKEN` through the environment. Local requests can run anonymously, subject to rate limits.
Keep credentials out of command arguments, output files and logs. Use a fresh output directory each time.
The tests use a disposable local Git remote. Run publication only through the approved workflow.

## JSON schema version 1

The future website can read the UTF-8 document at
`https://raw.githubusercontent.com/moorwp-jpg/Auto-Framing-For-OBS/project-stats/stats.json` after bootstrap.
Use the same base URL for the SVGs. Check `schema_version` before consuming the data and keep a last known
good response or show unavailable data on fetch or validation failure. A missing count is unavailable. A
numeric zero means GitHub reported zero. Never substitute zero for failure.

| Field | Type and meaning |
| --- | --- |
| `schema_version` | Integer `1`. Increment for incompatible contract changes. |
| `repository` | String `moorwp-jpg/Auto-Framing-For-OBS`. |
| `stars` | Nonnegative integer from `stargazers_count`. |
| `downloads` | Object of nonnegative integers. `total` is the sum of all qualifying packages. `cpu` plus `directml` and `installer` plus `zip` each equal the total. |
| `releases` | Object keyed by tag. Each entry has `published_at` (UTC timestamp), `prerelease` (boolean), `packages` (filename to integer count) and `total` (sum of package counts). |
| `preview` | Object with `version` (tag including `v`), `published_at`, `url` (release page) and `packages`. |
| `preview.packages` | Object keyed by `cpu` and `directml`. Each contains `installer` and `zip` objects with absolute GitHub `url` and matching `sha256_url` strings. |

Use `preview.packages.cpu.installer.url` for the recommended installer and the sibling `sha256_url` for
verification. Use the preview page for release notes. Dates are GitHub publication dates in UTC, not refresh
times. No generation timestamp is stored. Identical data produces identical bytes. A branch commit time marks
the last change, so consult the workflow run history for the last successful check.

## Counting rules

Count each qualifying asset's GitHub `download_count` once across all published releases, including prereleases.
These are downloads, not unique users or successful installations. Exclude drafts, checksums, generated source
archives, debug files and unrelated assets. Follow pagination on the repository releases endpoint. Preview
selection uses the most recent published prerelease by `published_at`, breaking ties by tag.

The tag must match `vMAJOR.MINOR.PATCH`. The CPU stem is `obs-auto-framing-<tag>-windows-x64`. DirectML appends
`-directml`. Only the exact `-installer.exe` and `.zip` suffixes count. Each package needs a matching
`.sha256` asset. The v0.1 series shipped CPU ZIPs only. The v0.2 series added CPU installers. From v0.3.0
both editions need both packages. The current preview requires all four packages and their checksums.

The generator rejects duplicate IDs, duplicate tags or packages, mismatched URLs, missing expected assets and
invalid counts. It validates all six files before transfer. Publication checks the transferred files against
the canonical JSON and SVG output and compares each previous package count. A missing release, changed
publication metadata or a lower count stops publication. Stars can decrease normally.

## Workflow and bootstrap

The workflow runs daily at 04:17 UTC, when a release is published (including a prerelease), and on manual
dispatch from `main`. It reads the generator from `main` even for release events. The publication job checks
out the same commit. A single concurrency group serializes runs. GitHub may replace an older pending run.
The first job uses `contents: read` and transfers only the six files in a one-day artifact. Only the
publication job needs `contents: write`. Checkout credentials are never persisted.

1. Before approving the merge, confirm the [ruleset](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/rules)
   and Actions policy allow the workflow token to create and update `project-stats`. Verify Pages serves
   `main` from its root and the statistics branch is absent or contains only a validated snapshot.
   If blocked, stop and ask the maintainer to review a separate snapshot update by pull request.
2. After approval and merge, open **Actions → Project statistics → Run workflow** and select `main`.
   A scheduled or release run may already have initialized the branch. Check the actual job permissions and
   logs. The first successful run creates an independent root commit with just the six files.
3. Check all six raw URLs, the release links, counts and SVG titles. Confirm a second run with identical
   data reports **No changes** and leaves the tip unchanged.
4. Check the five active README badge links and the native CI badge in GitHub. Allow time for image caches
   to refresh after publication.

## Badge palette migration

The first hosted snapshot used lowercase `#0969da` for all five values. The publisher accepts that exact
canonical set only when reading the existing branch tip. Incoming snapshots must use the new colors.
Both paths validate canonical JSON, all SVG bytes and the complete file set. Mixed palettes and edited
SVGs fail validation. All previous download counts and release metadata still pass the history checks.

After approval and merge, check the next scheduled run or dispatch **Project statistics** from `main`.
The normal non-force push replaces all five SVGs in one commit. Compare the raw files with the table below.
The JSON schema stays at version 1. With unchanged data, its bytes stay identical. Confirm a second run
with identical inputs reports **No changes**.

| Badge | Value background |
| --- | --- |
| Package downloads | `#0F766E` |
| Preview | `#946000` |
| GitHub stars | `#8250DF` |
| Platform | `#0969DA` |
| License | `#216E39` |

If a rollback is needed, keep validation compatible with both complete previous palettes. A blue-only
validator would reject a migrated tip. Never edit the branch directly or force-push it.

## Failure recovery and release maintenance

Publication builds a complete tree in an isolated temporary Git repository. A single normal push updates
only `refs/heads/project-stats`. Concurrent conflicting updates are rejected. API, validation and generation
errors leave the last successful branch tip in place. Check Actions logs for rate limits, missing assets,
branch rules or denied permissions. Wait for the rate limit to reset or resolve the underlying issue, then
dispatch from `main` again. Investigate legitimate asset replacements or count corrections with the maintainer
before changing the history checks. Do not force-push, bypass protections or add credentials.

For each preview, update the README's version, direct package and checksum links, PowerShell example and
release notes link during release preparation. Verify all targets against the reviewed draft, then check
the published release and the statistics run. Update the generator, tests and contract together if package
names or edition layouts change. The scheduled workflow never rewrites the README or deploys a website.
