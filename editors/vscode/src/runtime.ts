import * as cp from 'child_process';
import * as crypto from 'crypto';
import * as fs from 'fs';
import * as http from 'http';
import * as https from 'https';
import * as net from 'net';
import * as path from 'path';
import * as tls from 'tls';

export const DEFAULT_GITHUB_REPO = 'PikachuHy/guile_cpp';
export const DEFAULT_RELEASES_PAGE = `https://github.com/${DEFAULT_GITHUB_REPO}/releases`;

export type RuntimeTarget = 'macos-arm64' | 'linux-x86_64';

export interface DownloadProgress {
  message?: string;
  increment?: number;
}

export interface DownloadOptions {
  storageRoot: string;
  version: string;
  target?: RuntimeTarget;
  baseUrl?: string;
  proxyUrl?: string;
  log?: (line: string) => void;
  onProgress?: (p: DownloadProgress) => void;
  isCancelled?: () => boolean;
}

export function detectPlatformTarget(
  platform: NodeJS.Platform = process.platform,
  arch: string = process.arch
): RuntimeTarget | undefined {
  if (platform === 'darwin' && arch === 'arm64') {
    return 'macos-arm64';
  }
  if (platform === 'linux' && arch === 'x64') {
    return 'linux-x86_64';
  }
  return undefined;
}

export function normalizeTag(version: string): string {
  const trimmed = version.trim();
  return trimmed.startsWith('v') ? trimmed : `v${trimmed}`;
}

export function buildArtifactName(version: string, target: RuntimeTarget): string {
  return `guile_cpp-${normalizeTag(version)}-${target}.tar.gz`;
}

export function buildDefaultBaseUrl(version: string): string {
  return `https://github.com/${DEFAULT_GITHUB_REPO}/releases/download/${normalizeTag(version)}`;
}

export function isExecutableFile(p: string): boolean {
  try {
    fs.accessSync(p, fs.constants.X_OK);
    return fs.statSync(p).isFile();
  } catch {
    return false;
  }
}

export function getManagedRuntimeDir(
  storageRoot: string,
  version: string,
  target: RuntimeTarget
): string {
  return path.join(storageRoot, 'runtime', `${normalizeTag(version)}-${target}`);
}

export function getManagedGuilePath(
  storageRoot: string,
  version: string,
  target: RuntimeTarget
): string {
  const tag = normalizeTag(version);
  return path.join(
    getManagedRuntimeDir(storageRoot, version, target),
    `guile_cpp-${tag}-${target}`,
    'bin',
    'guile'
  );
}

export class DownloadCancelledError extends Error {
  constructor() {
    super('Download cancelled by user.');
    this.name = 'DownloadCancelledError';
  }
}

function parseSemverTuple(entryName: string): [number, number, number] {
  const m = /^v?(\d+)\.(\d+)\.(\d+)/.exec(entryName);
  if (!m) {
    return [0, 0, 0];
  }
  return [Number(m[1]), Number(m[2]), Number(m[3])];
}

function compareSemverDesc(a: string, b: string): number {
  const pa = parseSemverTuple(a);
  const pb = parseSemverTuple(b);
  for (let i = 0; i < 3; i++) {
    if (pa[i] !== pb[i]) {
      return pb[i] - pa[i];
    }
  }
  return b.localeCompare(a);
}

export function findManagedGuileBinary(
  storageRoot: string,
  preferredVersion: string,
  target: RuntimeTarget | undefined = detectPlatformTarget()
): string | undefined {
  if (!target) {
    return undefined;
  }
  const exact = getManagedGuilePath(storageRoot, preferredVersion, target);
  if (isExecutableFile(exact)) {
    return exact;
  }
  const runtimeBase = path.join(storageRoot, 'runtime');
  if (!fs.existsSync(runtimeBase)) {
    return undefined;
  }
  try {
    const entries = fs
      .readdirSync(runtimeBase)
      .filter(
        (name) =>
          name.endsWith(`-${target}`) && !name.includes('.staging') && !name.includes('.bak')
      )
      .sort(compareSemverDesc);
    for (const entry of entries) {
      const cand = path.join(runtimeBase, entry, `guile_cpp-${entry}`, 'bin', 'guile');
      if (isExecutableFile(cand)) {
        return cand;
      }
    }
  } catch {
    // Ignore unreadable storage directory
  }
  return undefined;
}

export function parseSha256Sums(text: string): Map<string, string> {
  const map = new Map<string, string>();
  for (const rawLine of text.split(/\r?\n/)) {
    const line = rawLine.trim();
    if (!line || line.startsWith('#')) {
      continue;
    }
    const m = /^([0-9a-fA-F]{64})\s+\*?(.+)$/.exec(line);
    if (m) {
      const hash = m[1].toLowerCase();
      const file = path.basename(m[2].trim());
      map.set(file, hash);
    }
  }
  return map;
}

export function sha256File(filePath: string): Promise<string> {
  return new Promise((resolve, reject) => {
    const h = crypto.createHash('sha256');
    const rs = fs.createReadStream(filePath);
    rs.on('error', reject);
    rs.on('data', (chunk) => h.update(chunk));
    rs.on('end', () => resolve(h.digest('hex')));
  });
}

function resolveProxyForUrl(targetUrl: URL, configuredProxy?: string): URL | undefined {
  const raw =
    (configuredProxy || '').trim() ||
    (targetUrl.protocol === 'https:'
      ? process.env.HTTPS_PROXY || process.env.https_proxy
      : process.env.HTTP_PROXY || process.env.http_proxy) ||
    '';
  if (!raw) {
    return undefined;
  }
  const noProxy = (process.env.NO_PROXY || process.env.no_proxy || '')
    .split(',')
    .map((s) => s.trim().toLowerCase())
    .filter(Boolean);
  const host = targetUrl.hostname.toLowerCase();
  for (const entry of noProxy) {
    if (entry === '*' || host === entry || (entry.startsWith('.') && host.endsWith(entry))) {
      return undefined;
    }
    if (!entry.startsWith('.') && host.endsWith(`.${entry}`)) {
      return undefined;
    }
  }
  try {
    return new URL(raw.includes('://') ? raw : `http://${raw}`);
  } catch {
    return undefined;
  }
}

function openConnectTunnel(proxy: URL, targetHost: string, targetPort: number): Promise<net.Socket> {
  return new Promise((resolve, reject) => {
    const headers: Record<string, string> = {
      Host: `${targetHost}:${targetPort}`,
    };
    if (proxy.username || proxy.password) {
      const creds = Buffer.from(
        `${decodeURIComponent(proxy.username)}:${decodeURIComponent(proxy.password)}`
      ).toString('base64');
      headers['Proxy-Authorization'] = `Basic ${creds}`;
    }
    const isHttpsProxy = proxy.protocol === 'https:';
    const proxyReqFn = isHttpsProxy ? https.request : http.request;
    const req = proxyReqFn({
      host: proxy.hostname,
      port: Number(proxy.port) || (isHttpsProxy ? 443 : 8080),
      method: 'CONNECT',
      path: `${targetHost}:${targetPort}`,
      headers,
      agent: false,
      timeout: 30000,
    });
    req.on('connect', (res, socket) => {
      if (res.statusCode && res.statusCode >= 200 && res.statusCode < 300) {
        resolve(socket);
      } else {
        socket.destroy();
        reject(new Error(`Proxy CONNECT failed with HTTP ${res.statusCode ?? 'unknown'}`));
      }
    });
    req.on('timeout', () => {
      req.destroy(new Error('Proxy CONNECT timed out'));
    });
    req.on('error', reject);
    req.end();
  });
}

async function httpGetResponse(
  rawUrl: string,
  proxyUrl: string | undefined,
  isCancelled?: () => boolean,
  maxRedirects = 8
): Promise<http.IncomingMessage> {
  let current = rawUrl;
  for (let redirects = 0; redirects <= maxRedirects; redirects++) {
    if (isCancelled?.()) {
      throw new DownloadCancelledError();
    }
    const parsed = new URL(current);
    const proxy = resolveProxyForUrl(parsed, proxyUrl);
    let tunnel: net.Socket | undefined;
    if (parsed.protocol === 'https:' && proxy) {
      const port = Number(parsed.port) || 443;
      tunnel = await openConnectTunnel(proxy, parsed.hostname, port);
      if (isCancelled?.()) {
        tunnel.destroy();
        throw new DownloadCancelledError();
      }
    }

    const res = await new Promise<http.IncomingMessage>((resolve, reject) => {
      const headers: Record<string, string> = {
        'User-Agent': 'guile-lsp-vscode',
        Accept: '*/*',
      };
      let req: http.ClientRequest;
      if (parsed.protocol === 'https:') {
        if (tunnel) {
          const activeTunnel = tunnel;
          const port = Number(parsed.port) || 443;
          req = https.request(
            {
              hostname: parsed.hostname,
              port,
              path: `${parsed.pathname}${parsed.search}`,
              method: 'GET',
              headers,
              agent: false,
              createConnection: () =>
                tls.connect({
                  socket: activeTunnel,
                  servername: parsed.hostname,
                }),
            },
            resolve
          );
        } else {
          req = https.request(parsed, { method: 'GET', headers }, resolve);
        }
      } else if (parsed.protocol === 'http:') {
        if (proxy) {
          if (proxy.username || proxy.password) {
            const creds = Buffer.from(
              `${decodeURIComponent(proxy.username)}:${decodeURIComponent(proxy.password)}`
            ).toString('base64');
            headers['Proxy-Authorization'] = `Basic ${creds}`;
          }
          const isHttpsProxy = proxy.protocol === 'https:';
          const proxyReqFn = isHttpsProxy ? https.request : http.request;
          req = proxyReqFn(
            {
              hostname: proxy.hostname,
              port: Number(proxy.port) || (isHttpsProxy ? 443 : 8080),
              path: parsed.toString(),
              method: 'GET',
              headers,
              agent: false,
            },
            resolve
          );
        } else {
          req = http.request(parsed, { method: 'GET', headers }, resolve);
        }
      } else {
        reject(new Error(`Unsupported URL protocol: ${parsed.protocol}`));
        return;
      }
      req.setTimeout(30000, () => req.destroy(new Error(`Request timed out: ${current}`)));
      req.on('error', (err) => {
        if (tunnel && !tunnel.destroyed) {
          tunnel.destroy();
        }
        reject(err);
      });
      req.end();
    });

    const code = res.statusCode ?? 0;
    if (code >= 300 && code < 400 && res.headers.location) {
      res.resume();
      const nextUrl = new URL(res.headers.location, current);
      if (parsed.protocol === 'https:' && nextUrl.protocol !== 'https:') {
        throw new Error(`Refusing insecure redirect downgrade from HTTPS to ${nextUrl.protocol}`);
      }
      current = nextUrl.toString();
      continue;
    }
    if (code < 200 || code >= 300) {
      res.resume();
      throw new Error(`HTTP ${code} while fetching ${current}`);
    }
    return res;
  }
  throw new Error(`Too many redirects while fetching ${rawUrl}`);
}

async function fetchText(
  rawUrl: string,
  proxyUrl?: string,
  isCancelled?: () => boolean
): Promise<string> {
  const res = await httpGetResponse(rawUrl, proxyUrl, isCancelled);
  return new Promise((resolve, reject) => {
    const chunks: Buffer[] = [];
    res.on('data', (chunk: Buffer) => {
      if (isCancelled?.()) {
        res.destroy();
        reject(new DownloadCancelledError());
        return;
      }
      chunks.push(chunk);
    });
    res.on('end', () => resolve(Buffer.concat(chunks).toString('utf8')));
    res.on('error', reject);
  });
}

async function downloadToFile(
  rawUrl: string,
  destPath: string,
  proxyUrl: string | undefined,
  onProgress?: (p: DownloadProgress) => void,
  isCancelled?: () => boolean
): Promise<void> {
  const res = await httpGetResponse(rawUrl, proxyUrl, isCancelled);
  const totalBytes = Number(res.headers['content-length'] || 0);
  let received = 0;
  let lastPercent = 0;

  await new Promise<void>((resolve, reject) => {
    let settled = false;
    const ws = fs.createWriteStream(destPath);
    const cleanupAndReject = (err: Error) => {
      if (settled) {
        return;
      }
      settled = true;
      res.destroy();
      ws.destroy();
      try {
        if (fs.existsSync(destPath)) {
          fs.unlinkSync(destPath);
        }
      } catch {
        // Ignore cleanup failure
      }
      reject(err);
    };

    res.on('data', (chunk: Buffer) => {
      if (settled) {
        return;
      }
      if (isCancelled?.()) {
        cleanupAndReject(new DownloadCancelledError());
        return;
      }
      received += chunk.length;
      if (totalBytes > 0 && onProgress) {
        const pct = Math.min(100, Math.floor((received / totalBytes) * 100));
        if (pct > lastPercent) {
          const mbDone = (received / (1024 * 1024)).toFixed(1);
          const mbTot = (totalBytes / (1024 * 1024)).toFixed(1);
          onProgress({ increment: pct - lastPercent, message: `${mbDone} / ${mbTot} MB` });
          lastPercent = pct;
        }
      }
    });
    res.on('error', cleanupAndReject);
    ws.on('error', cleanupAndReject);
    ws.on('finish', () => {
      if (!settled) {
        settled = true;
        resolve();
      }
    });
    res.pipe(ws);
  });
}

function extractTarGz(archivePath: string, destDir: string): Promise<void> {
  return new Promise((resolve, reject) => {
    fs.mkdirSync(destDir, { recursive: true });
    cp.execFile('tar', ['-xzf', archivePath, '-C', destDir], (err, _stdout, stderr) => {
      if (err) {
        reject(new Error(`tar extraction failed: ${stderr.trim() || err.message}`));
        return;
      }
      resolve();
    });
  });
}

export async function downloadAndInstallRuntime(opts: DownloadOptions): Promise<string> {
  const target = opts.target ?? detectPlatformTarget();
  if (!target) {
    throw new Error(
      `No prebuilt guile_cpp binary is available for ${process.platform}/${process.arch}.`
    );
  }
  const tag = normalizeTag(opts.version);
  const archiveName = buildArtifactName(tag, target);
  const baseUrl = (opts.baseUrl || '').trim().replace(/\/+$/, '') || buildDefaultBaseUrl(tag);
  const archiveUrl = `${baseUrl}/${archiveName}`;
  const sumsUrl = `${baseUrl}/SHA256SUMS.txt`;

  const runtimeBase = path.join(opts.storageRoot, 'runtime');
  fs.mkdirSync(runtimeBase, { recursive: true });

  const unique = `${process.pid}-${Date.now()}-${crypto.randomBytes(4).toString('hex')}`;
  const finalDir = getManagedRuntimeDir(opts.storageRoot, tag, target);
  const stagingDir = `${finalDir}.staging-${unique}`;
  const backupDir = `${finalDir}.bak-${unique}`;
  const tmpArchive = path.join(runtimeBase, `.${archiveName}.${unique}.tmp`);

  try {
    opts.log?.(`[guile-lsp] Downloading ${archiveUrl}`);
    opts.onProgress?.({ message: `Downloading ${archiveName}...` });
    await downloadToFile(archiveUrl, tmpArchive, opts.proxyUrl, opts.onProgress, opts.isCancelled);

    if (opts.isCancelled?.()) {
      throw new DownloadCancelledError();
    }

    opts.onProgress?.({ message: 'Verifying SHA-256 checksum...' });
    let expectedHash: string | undefined;
    try {
      const sumsText = await fetchText(sumsUrl, opts.proxyUrl, opts.isCancelled);
      const sums = parseSha256Sums(sumsText);
      expectedHash = sums.get(archiveName);
      if (!expectedHash) {
        throw new Error(`SHA256SUMS.txt does not contain an entry for ${archiveName}`);
      }
    } catch (err) {
      if (err instanceof DownloadCancelledError) {
        throw err;
      }
      throw new Error(
        `Unable to verify checksum from ${sumsUrl}: ${err instanceof Error ? err.message : String(err)}`
      );
    }

    if (opts.isCancelled?.()) {
      throw new DownloadCancelledError();
    }

    const actualHash = await sha256File(tmpArchive);
    if (actualHash !== expectedHash) {
      throw new Error(
        `SHA-256 checksum mismatch for ${archiveName} (expected ${expectedHash}, got ${actualHash})`
      );
    }
    opts.log?.(`[guile-lsp] Verified SHA-256: ${actualHash}`);

    if (opts.isCancelled?.()) {
      throw new DownloadCancelledError();
    }

    opts.onProgress?.({ message: 'Extracting guile_cpp runtime...' });
    await extractTarGz(tmpArchive, stagingDir);

    if (opts.isCancelled?.()) {
      throw new DownloadCancelledError();
    }

    const stagedGuile = path.join(stagingDir, `guile_cpp-${tag}-${target}`, 'bin', 'guile');
    if (!fs.existsSync(stagedGuile)) {
      throw new Error(`Downloaded archive did not contain expected binary at ${stagedGuile}`);
    }
    fs.chmodSync(stagedGuile, 0o755);

    const hadExisting = fs.existsSync(finalDir);
    if (hadExisting) {
      fs.renameSync(finalDir, backupDir);
    }
    try {
      fs.renameSync(stagingDir, finalDir);
    } catch (swapErr) {
      if (hadExisting && fs.existsSync(backupDir) && !fs.existsSync(finalDir)) {
        try {
          fs.renameSync(backupDir, finalDir);
        } catch {
          // Best-effort rollback
        }
      }
      throw swapErr;
    }
    if (fs.existsSync(backupDir)) {
      try {
        fs.rmSync(backupDir, { recursive: true, force: true });
      } catch {
        // Non-fatal backup cleanup
      }
    }

    const installedGuile = getManagedGuilePath(opts.storageRoot, tag, target);
    opts.log?.(`[guile-lsp] Installed guile_cpp runtime at ${installedGuile}`);
    return installedGuile;
  } finally {
    try {
      if (fs.existsSync(tmpArchive)) {
        fs.unlinkSync(tmpArchive);
      }
    } catch {
      // Ignore temp cleanup failure
    }
    try {
      if (fs.existsSync(stagingDir)) {
        fs.rmSync(stagingDir, { recursive: true, force: true });
      }
    } catch {
      // Ignore staging cleanup failure
    }
  }
}
