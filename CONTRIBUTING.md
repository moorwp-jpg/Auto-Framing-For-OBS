# Contributing

Windows is the primary supported platform. Portable core development requires CMake 3.28 or newer, a C++17 compiler,
PowerShell 7 and clang-format 22.x; it does not require OBS, ONNX Runtime, or model files. Building the plugin and the
release packages is described in the [developer guide](docs/development.md#build).

Run the canonical checks before opening a pull request:

```powershell
pwsh -NoProfile -File scripts/verify_repo.ps1 -Clean
```

For statistics or badge changes, run the [offline fixtures](docs/project-stats.md#local-checks) separately.
Review the [bootstrap and release procedure](docs/project-stats.md#workflow-and-bootstrap) before changing
badge references or version-specific download links. For homepage changes, follow the
[website preview and verification guide](docs/website.md#local-preview).

Keep OBS callbacks thin, place portable behavior in `obs-auto-framing-core`, preserve bounded scheduling and
generation rejection, and add focused tests for behavioral changes. Public packages use YOLOX-Tiny by default, and
both editions start new filters on CPU processing. Generated models, build output, archives, installers, and
checksums are release artifacts and must not be committed.

Update the documentation when behavior, packaging, settings or the runtime status response change.

Pull requests must state which automated checks, full plugin builds (CPU and DirectML), package validation, and
manual OBS tests were actually performed.

Contributions are accepted under the project's licence, GPL-2.0-or-later with the additional permission for ONNX
Runtime and DirectML described in [LICENSE](LICENSE).
