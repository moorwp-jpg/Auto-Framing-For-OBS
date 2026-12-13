# Codex Repository Guide

## Repository purpose

This is the stable public preview repository for Auto Framing For OBS. Experimental work is developed separately and
must not be mentioned, copied, or enabled accidentally. Public changes use conservative defaults and dependencies
that can be distributed publicly.

## Architecture invariants

- Detection provides candidates; ByteTrack or Simple IoU owns track identity and continuity.
- Subject Lock constrains selection of tracked identities.
- ONNX Runtime session creation and inference never run on the OBS render thread.
- Worker scheduling remains bounded and stale pipeline generations are rejected.
- Missing models fail safely.
- CPU is the default Processing choice in both editions. GPU (DirectML) processing is optional, and its failures fall
  back to CPU processing.
- Optional composition paths that public builds keep off stay off and never create, recover, replace, or change track
  identities.
- YOLOX-Tiny is the public/default model, and packages remain functional without non-public assets.

## Generated artifacts

Never commit `.onnx`, `.pt`, `.zip`, `.exe`, `.pdb`, `.sha256`, build or package-staging directories, generated
installers, or downloaded third-party binaries.

## Verification

Run:

```powershell
pwsh -NoProfile -File scripts/verify_repo.ps1
```

## Definition of done

Relevant tests, C++ formatting, PowerShell syntax checks and the script policy tests pass. Review public packaging
boundaries for both editions and update documentation, introduce no non-public references or artifacts, and report
manual OBS validation truthfully.

Read [CONTRIBUTING.md](CONTRIBUTING.md), [docs/architecture.md](docs/architecture.md), [docs/ci.md](docs/ci.md),
[docs/release_checklist.md](docs/release_checklist.md) and [SECURITY.md](SECURITY.md). Scoped guidance applies in
[src/AGENTS.md](src/AGENTS.md) and [scripts/AGENTS.md](scripts/AGENTS.md).
