const repository = 'C0DE-Z/Z';
export const github = `https://github.com/${repository}`;
export const releases = `${github}/releases`;
const api = `https://api.github.com/repos/${repository}/releases`;

// These are the artifacts published by auto_release.yml, in display order.
const packages = [
  ['Setup-Windows-x64.exe', 'Windows', 'x64 installer'],
  ['Windows-x64.zip', 'Windows', 'x64 portable ZIP'],
  ['macOS.zip', 'macOS', 'ZIP'],
  ['Linux-x64.tar.gz', 'Linux', 'x64 tar.gz'],
];

export function downloads(release) {
  return packages.flatMap(([suffix, platform, format]) => {
    const asset = release.assets?.find(file =>
      file.name === `Z-VideoEditor-${suffix}` && file.state === 'uploaded' && file.size > 0
    );
    if (!asset) return [];
    return [{ platform, format, url: asset.browser_download_url, size: asset.size }];
  });
}

function isBeta(release) {
  return release.prerelease || /-dev\.|beta/i.test(release.tag_name);
}

export function selectChannels(latest, recent) {
  const published = recent.filter(item => item?.tag_name && !item.draft)
    .sort((a, b) => Date.parse(b.published_at) - Date.parse(a.published_at));
  // GitHub's designated latest release can differ from the last one published.
  const stable = latest?.tag_name && !latest.draft && !isBeta(latest)
    ? latest : published.find(item => !isBeta(item));
  return { stable, beta: published.find(isBeta) };
}

async function request(path, signal) {
  const response = await fetch(api + path, { signal, credentials: 'omit' });
  if (!response.ok) throw new Error(`GitHub releases: HTTP ${response.status}`);
  return response.json();
}

export async function loadChannels(signal) {
  // The workflow retains ten dev builds. Query both endpoints so a burst of
  // beta releases never displaces the stable download, or vice versa.
  const [latest, recent] = await Promise.allSettled([
    request('/latest', signal), request('?per_page=20', signal),
  ]);
  const list = Array.isArray(recent.value) ? recent.value : null;
  const { stable, beta } = selectChannels(latest.value, list ?? []);
  return {
    stable: { release: stable, unavailable: !stable && latest.status === 'rejected' },
    beta: { release: beta, unavailable: !list },
  };
}
