# Script guidance

- Use `$ErrorActionPreference = "Stop"` and validate paths and inputs explicitly.
- Release, packaging, installer and runtime-download scripts require PowerShell 7 (`#Requires -Version 7.0`).
- Resolve project-relative paths safely, including paths containing spaces.
- Package from explicit public allowlists for each edition and never include non-public models or notices.
- Keep packaged runtime files equal to their pins in `artifact_manifest.json`.
- Tests never publish, install, uninstall, or alter repository settings; publishing defaults to dry run. Installer
  runtime tests use disposable portable OBS folders under `out` with `/CURRENTUSER`, never a real OBS installation.
- Keep generated artifacts outside Git and make missing-input and include/exclude errors actionable.
