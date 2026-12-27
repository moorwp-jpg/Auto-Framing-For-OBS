"use strict";

const repository = "moorwp-jpg/Auto-Framing-For-OBS";
const releases = "https://github.com/" + repository + "/releases";
const snapshot = "https://raw.githubusercontent.com/" + repository + "/project-stats/stats.json";

const toggle = document.querySelector("#theme");
const preference = matchMedia("(prefers-color-scheme: dark)");

function showTheme(dark) {
  toggle.setAttribute("aria-pressed", String(dark));
  toggle.querySelector("span").textContent = dark ? "☀" : "☾";
}

showTheme(preference.matches);
toggle.hidden = false;
preference.addEventListener("change", event => {
  if (!document.documentElement.dataset.theme) showTheme(event.matches);
});
toggle.addEventListener("click", () => {
  const dark = toggle.getAttribute("aria-pressed") !== "true";
  document.documentElement.dataset.theme = dark ? "dark" : "light";
  showTheme(dark);
});

function check(condition) {
  if (!condition) throw new Error("Invalid statistics snapshot");
}

function exactKeys(value, keys) {
  check(value && typeof value === "object" && !Array.isArray(value));
  check(Object.keys(value).length === keys.length && keys.every(key => Object.hasOwn(value, key)));
}

function count(value) {
  check(Number.isSafeInteger(value) && value >= 0);
  return value;
}

function validate(data) {
  check(data.schema_version === 1 && data.repository === repository);
  count(data.stars);
  const totals = { total: 0, cpu: 0, directml: 0, installer: 0, zip: 0 };
  exactKeys(data.downloads, Object.keys(totals));
  const preview = data.preview;
  exactKeys(preview.packages, ["cpu", "directml"]);
  let latest = "";
  let latestDate = "";
  for (const [tag, release] of Object.entries(data.releases)) {
    const version = /^v(0|[1-9][0-9]{0,5})\.(0|[1-9][0-9]{0,5})\.(0|[1-9][0-9]{0,5})$/.exec(tag);
    check(version && typeof release.prerelease === "boolean");
    const date = release.published_at;
    check(typeof date === "string" && /^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$/.test(date));
    check(new Date(date).toISOString() === date.replace("Z", ".000Z"));
    if (release.prerelease && (date > latestDate || (date === latestDate && tag > latest))) {
      latest = tag;
      latestDate = date;
    }
    const series = Number(version[1]) ? 3 : Number(version[2]);
    check(series >= 1);
    const names = [];
    let subtotal = 0;
    for (const edition of series >= 3 ? ["cpu", "directml"] : ["cpu"]) {
      const stem = "obs-auto-framing-" + tag + "-windows-x64" + (edition === "cpu" ? "" : "-directml");
      for (const type of series >= 2 ? ["installer", "zip"] : ["zip"]) {
        const name = stem + (type === "zip" ? ".zip" : "-installer.exe");
        names.push(name);
        const amount = count(release.packages[name]);
        subtotal += amount;
        totals[edition] += amount;
        totals[type] += amount;
        if (tag === preview.version) {
          const asset = preview.packages[edition][type];
          const url = releases + "/download/" + tag + "/" + name;
          check(asset.url === url && asset.sha256_url === url + ".sha256");
        }
      }
    }
    exactKeys(release.packages, names);
    check(count(release.total) === subtotal);
    totals.total += subtotal;
  }
  for (const [key, value] of Object.entries(totals)) check(count(data.downloads[key]) === value);
  check(latest && preview.version === latest && preview.published_at === latestDate);
  check(preview.url === releases + "/tag/" + latest);
  for (const edition of Object.values(preview.packages)) exactKeys(edition, ["installer", "zip"]);
  check(!/^v0\.[12]\./.test(latest));
}

async function refresh() {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), 6000);
  try {
    const response = await fetch(snapshot, { credentials: "omit", redirect: "error", signal: controller.signal });
    check(response.ok);
    const data = await response.json();
    validate(data);
    const preview = data.preview;
    const links = Array.from(document.querySelectorAll("[data-package]"), link => {
      const [edition, type, field] = link.dataset.package.split(".");
      return [link, preview.packages[edition][type][field]];
    });
    for (const [link, url] of links) link.href = url;
    for (const link of document.querySelectorAll("[data-release]")) link.href = preview.url;
    for (const label of document.querySelectorAll("[data-version]")) label.textContent = preview.version;
    document.querySelector("#count").textContent = data.downloads.total.toLocaleString("en-US");
  } catch {
    // Keep the static release and checksum links together when statistics are unavailable.
  } finally {
    clearTimeout(timer);
  }
}

refresh();
