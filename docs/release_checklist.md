# v0.3.1 Preview release checklist

Use this checklist first on the release-preparation PR, then repeat it against artifacts built from the merged public
`main`. Do not tag or publish from a feature branch. Run the PowerShell scripts with PowerShell 7 (`pwsh -NoProfile -File`).
Record what was run; never mark a manual OBS check as done unless it was performed.

## Repository and verification

- [ ] Confirm `buildspec.json` reports `0.3.1` and `Preview`.
- [ ] Confirm `installer/payload-policy.json` pins every published release, including the previous one; an installer
      refuses an installation that it does not know.
- [ ] Confirm the working tree is clean and public `main` matches `origin/main`.
- [ ] Run `scripts/verify_repo.ps1 -Clean` (RelWithDebInfo) and with `-BuildConfig Debug`.
- [ ] Build the full public plugin with MSVC for both editions: the CPU build against `third_party/onnxruntime` and the
      DirectML build against the runtime staged by `download_onnxruntime_directml.ps1`.
- [ ] Confirm both builds report `0.3.1 Preview (public build, commit <commit>)` with no `-dirty` suffix.
- [ ] Confirm `scripts/artifact_manifest.json` pins match the downloaded ONNX Runtime, DirectML and YOLOX-Tiny files.

## Packages and installers

- [ ] Run `scripts/package_release.ps1` for the CPU build and `scripts/package_release.ps1 -BuildDir <dml build>
      -IncludeDirectML` for the DirectML build.
- [ ] Confirm both ZIPs and staging folders match the 13-file and 18-file layouts in `docs/release_layout.md`.
- [ ] Confirm YOLOX-Tiny is present and YOLOX-Nano, YOLOX-S, non-YOLOX or pose models, sources, PDBs and nested
      archives are absent.
- [ ] Confirm the ONNX Runtime licence files are in both ZIPs and the DirectML licence files are in the DirectML ZIP.
- [ ] Confirm `LICENSE` contains the additional permission for ONNX Runtime and DirectML, and `THIRD_PARTY_NOTICES.md`
      lists every bundled runtime.
- [ ] Run `scripts/build_installer.ps1` with Inno Setup 6.7.3 or newer; record the detected compiler path and version.
- [ ] Confirm `RedirectionGuard=yes`, `AllowUNCPath=no` and `AllowNetworkDrive=no` remain explicit.
- [ ] Confirm the installers are unsigned unless an actual code-signing step was completed.
- [ ] Record SHA-256 hashes and sizes for both ZIPs and both installers.

## Installer runtime validation

Use disposable portable OBS folders only, never a real OBS installation.

- [ ] Run `scripts/test_installer_runtime.ps1` and keep its result file.
- [ ] Confirm it covered clean installs of both editions, repair, upgrade from the v0.2.0 and v0.3.0 installers and
      from the v0.1.1, v0.2.0 and v0.3.0 ZIP layouts, CPU to DirectML and DirectML to CPU switching, and uninstall of
      both editions.
- [ ] Confirm a folder without `bin\64bit\obs64.exe`, a running `obs64.exe`, UNC and mapped network-drive folders,
      unknown or modified plugin files, a different shared runtime and a tampered ownership record are refused or
      preserved as documented, with no payload written.
- [ ] Confirm uninstall removes only hash-proven files that setup created and keeps pre-existing and modified files.
- [ ] Confirm silent install and uninstall success and failure exit codes.

## Manual OBS validation

- [ ] Install each edition with its installer into a test OBS folder and follow `docs/runtime_test_plan.md`.
- [ ] Confirm the Auto Framing filter appears, YOLOX-Tiny starts on the CPU, Runtime Statistics are coherent, and
      the framing controls and hotkeys work.
- [ ] In the DirectML edition, confirm GPU processing starts on the expected GPU, or falls back to the CPU with a clear
      reason.
- [ ] Confirm OBS closes normally after each test.
- [ ] After uninstalling, confirm OBS and unrelated plugins still work and no empty Auto Framing For OBS folders remain.

## Release dry run and post-merge publication

- [ ] Review `docs/release_notes/v0.3.1.md`.
- [ ] Check the README version, package and checksum links, verification command and notes against the planned
      release. Follow [statistics maintenance](project-stats.md#failure-recovery-and-release-maintenance).
- [ ] Review the [website fallback links](website.md#release-maintenance) against the planned release.
      After publication, check the homepage, statistics snapshot and all package and checksum URLs.
- [ ] Confirm all workflow `uses:` entries remain full-SHA pinned and use Node.js 24 actions.
- [ ] Run `scripts/publish_release.ps1 -NoAuthCheck` and confirm all eight assets in order, the exact `--target` and
      the exact `--repo`.
- [ ] Merge only after PR review; do not merge automatically.
- [ ] Rebuild and retest the exact final artifacts from merged `main`.
- [ ] Confirm publishing fetches `origin main --tags` and that the direct remote `main` equals the validated local
      `HEAD`.
- [ ] Run `scripts/publish_release.ps1 -Publish -Draft`.
- [ ] Inspect tag `v0.3.1`, title `Auto Framing For OBS v0.3.1 Preview`, prerelease status, notes, sizes and all
      hashes.
- [ ] Publish the draft only after final maintainer review.
- [ ] Verify the published README download targets and the project statistics run, including the current preview
      and its package and checksum links.
