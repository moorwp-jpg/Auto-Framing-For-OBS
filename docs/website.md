# Public website maintenance

GitHub Pages serves [Auto Framing For OBS](https://moorwp-jpg.github.io/Auto-Framing-For-OBS/) from `main` at the
repository root. The root `index.html` supplies the homepage. The existing Pages and Jekyll settings
continue to render Markdown documentation, including `docs/install.html` and `docs/troubleshooting.html`.
Keep links to site assets relative to the homepage so they work below the repository subpath.

## Local preview

The site needs no build, package manager or external libraries. From the checkout's parent directory,
serve the public checkout on loopback with Python 3. Replace the example folder name with the actual
checkout name. Use `py -3` on Windows.

```sh
python3 -m http.server 8000 --bind 127.0.0.1
```

Open `http://127.0.0.1:8000/Auto-Framing-For-OBS/` for a checkout named `Auto-Framing-For-OBS`. Stop the
server with Ctrl+C. This preview serves static files and does not run Jekyll. The homepage links to
GitHub for documentation and releases. The only live data request reads the published statistics snapshot.

- `index.html` holds the content, fallback links, canonical URL, social metadata and SoftwareApplication data.
- `website/style.css` defines the layouts, keyboard focus and theme colors. The CSS follows the system
  preference. The button in `website/site.js` overrides the theme for this page view and exposes its
  pressed state. No cookies or storage are used. Motion effects respect reduced-motion preferences.
- `website/mark.svg` is the local favicon and brand mark. The hero's framing graphic is decorative CSS.
- `sitemap.xml` lists the public homepage and stable rendered documentation routes. Keep the root
  `google34189bce0a6d460c.html` verification file intact. A repository-subpath robots file would not
  control crawlers at the host root. Keep crawl settings at their existing defaults.

## Statistics and fallback links

The browser reads [stats.json](https://raw.githubusercontent.com/moorwp-jpg/Auto-Framing-For-OBS/project-stats/stats.json)
once without credentials. See the [version 1 contract](project-stats.md#json-schema-version-1). The script
checks the repository, schema, integer counts, release totals and current preview metadata. It requires
exact GitHub URLs for both editions, including every matching checksum. It updates the preview labels,
links and package download count together only after validation. These counts are snapshot values.
Publication dates describe releases. A newer preview can appear before the static page changes.
The tested OBS and Windows versions remain explicitly tied to v0.3.1 until new test results are
documented. The snapshot does not provide compatibility or feature information.

Without JavaScript or on a failed, timed-out or invalid response, the static preview and its links
remain available. The download count reads **Unavailable**. Check network access, CORS and the public
snapshot before investigating the script. For publication failures, follow the
[statistics recovery guide](project-stats.md#failure-recovery-and-release-maintenance).

## Release maintenance

When preparing a preview, update all static version labels, the hero installer and checksum, the
two edition cards and the release page links in `index.html`. Verify the eight distinct package
and checksum URLs against the reviewed draft, then against the published preview. Keep tested OBS
versions tied to the release actually tested. Review feature claims, warnings, platform support and
known limitations. Update the README and installation guide in the same release preparation. If the
package naming or schema changes, update the generator, browser validator and tests together.

## Future demonstration

Once the maintainer supplies real footage, insert a demonstration between Features and Downloads.
Export the original camera view and the filtered view side by side as one synchronized video with
clear labels. Provide MP4 and WebM sources under `website/` and a descriptive caption. Use a native
`video` element with `controls`, `playsinline` and `preload="metadata"`. Provide captions for speech
and a text description or transcript of the visual comparison. Require user-initiated playback,
including for viewers who prefer reduced motion. Test keyboard playback, mobile sizing and captions.
Keep the section absent until the actual files are available.

## Deployment checks

After approval and merge, check the existing Pages build, then visit the canonical URL. Verify the
homepage, relative CSS, script and favicon, sitemap, Google verification file and rendered documentation.
Test both themes and keyboard navigation at desktop and mobile widths. Confirm the downloaded snapshot
matches the visible release and count. Disable JavaScript and block the statistics request separately
to check usable fallbacks. Check all package and checksum links against GitHub Releases.

Follow the [palette migration](project-stats.md#badge-palette-migration) separately. If the homepage
needs rollback, revert the website changes through review and retain compatibility with the published
badge palette. Both package allowlists continue to ship the README and existing documents only.
Website files, media and statistics stay outside plugin packages.
