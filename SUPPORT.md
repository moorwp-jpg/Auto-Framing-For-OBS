# Support

Start with [installation](docs/install.md) and [troubleshooting](docs/troubleshooting.md).

Use GitHub Issues for reproducible public-preview bugs and feature requests. Security concerns follow
[SECURITY.md](SECURITY.md).

For a bug, include:

- OBS, Windows and plugin versions, including the plugin build label;
- the package (CPU or DirectML) and the Processing choice (CPU or GPU);
- source or camera type and resolution;
- selected preset, detection model, tracking algorithm and Subject Lock mode;
- the Framing line from the filter dialog;
- sanitized OBS log lines that contain `obs-auto-framing`;
- refreshed Runtime Statistics.

## Runtime Statistics

Open the filter properties, expand **Runtime Statistics**, and use **Refresh Runtime Status**. Copy the relevant
processing, detection, capture, tracker, track-count and crop fields into the report.

## Sanitizing OBS logs

Remove usernames, private filesystem paths, private URLs, stream keys, credentials, camera identifiers, and sensitive
scene or source names. Never attach sensitive video content. Keep the surrounding plugin messages and timestamps so a
report remains actionable.
