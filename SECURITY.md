# Security Policy

## Supported Versions

Only the latest Preview release is supported for security fixes and security-relevant bug reports.

## Reporting A Vulnerability

Do not publish exploit details, secrets, private URLs, credentials, or sensitive log contents in a public issue.
Use GitHub private vulnerability reporting or a draft security advisory when available. If no private channel is
available, open a minimal public issue without sensitive details and request private follow-up from the maintainer.

Please include enough context to reproduce and triage the issue when it is safe to share:

- A short description of the impact.
- Steps to reproduce.
- OBS version.
- Windows version.
- Plugin version and build label, as shown in Runtime Statistics or the OBS log.
- Package (CPU or DirectML) and the Processing choice (CPU or GPU).
- Camera/source type.
- Relevant OBS log snippet with sensitive details removed.
- Plugin runtime status.

Include the selected model and refreshed Runtime Statistics when safe.

## Model files and network exposure

Auto Framing For OBS loads ONNX model files with ONNX Runtime. A crafted model file can exploit flaws in ONNX
Runtime, so load only model files you trust. Release packaging checks the bundled YOLOX models against pinned
hashes. A custom model path loads whatever file it names.
[Dependencies and licences](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/dependencies.md) lists the known ONNX Runtime issues.

The optional runtime status request ([runtime status API](https://github.com/moorwp-jpg/Auto-Framing-For-OBS/blob/main/docs/obs_websocket_api.md)) only reads state. It is served
by obs-websocket, which listens on every network interface when its server is on. Keep obs-websocket authentication
on.

## Installers

The Windows installers are not code-signed. Download them only from the project's GitHub Releases and check the
published SHA-256 checksum before running them.
