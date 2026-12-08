import * as fs from 'fs';
import * as path from 'path';
import * as vscode from 'vscode';
import {
  LanguageClient,
  LanguageClientOptions,
  ServerOptions,
  TransportKind,
} from 'vscode-languageclient/node';
import {
  DEFAULT_RELEASES_PAGE,
  DownloadCancelledError,
  detectPlatformTarget,
  downloadAndInstallRuntime,
  findManagedGuileBinary,
  isExecutableFile,
} from './runtime';

let client: LanguageClient | undefined;
let fileWatcher: vscode.FileSystemWatcher | undefined;
let outputChannel: vscode.OutputChannel | undefined;
let traceOutputChannel: vscode.OutputChannel | undefined;
let restartInProgress = false;
let downloadInProgress = false;

function expandWorkspaceVar(raw: string, workspaceRoot: string | undefined): string {
  if (!workspaceRoot) {
    return raw;
  }
  return raw.replace(/\$\{workspaceFolder\}/g, workspaceRoot);
}

function getExtensionVersion(context: vscode.ExtensionContext): string {
  const pkg = context.extension.packageJSON as { version?: string } | undefined;
  return pkg?.version || '0.1.0';
}

function detectGuileBinary(
  context: vscode.ExtensionContext,
  config: vscode.WorkspaceConfiguration,
  workspaceRoot: string | undefined
): string | undefined {
  const configured = (config.get<string>('guilePath') || '').trim();
  if (configured.length > 0) {
    return expandWorkspaceVar(configured, workspaceRoot);
  }

  if (process.env.GUILE_BIN && isExecutableFile(process.env.GUILE_BIN)) {
    return process.env.GUILE_BIN;
  }

  const managed = findManagedGuileBinary(
    context.globalStorageUri.fsPath,
    getExtensionVersion(context)
  );
  if (managed) {
    return managed;
  }

  const searchBases = [
    workspaceRoot,
    context.extensionPath,
    path.dirname(context.extensionPath),
  ].filter((x): x is string => Boolean(x));
  for (const base of searchBases) {
    let cur = base;
    for (let depth = 0; depth < 5; depth++) {
      for (const rel of [
        path.join('build', 'guile'),
        path.join('guile_cpp', 'build', 'guile'),
        path.join('scheme_guile_cpp', 'build', 'guile'),
      ]) {
        const cand = path.join(cur, rel);
        if (isExecutableFile(cand)) {
          return cand;
        }
      }
      const parent = path.dirname(cur);
      if (parent === cur) {
        break;
      }
      cur = parent;
    }
  }

  const pathDirs = (process.env.PATH || '').split(path.delimiter);
  for (const binName of ['guile', 'guile3']) {
    for (const dir of pathDirs) {
      const full = path.join(dir, binName);
      if (isExecutableFile(full)) {
        return full;
      }
    }
  }

  return undefined;
}

function ensureOutputChannels(context: vscode.ExtensionContext): void {
  if (!outputChannel) {
    outputChannel = vscode.window.createOutputChannel('Guile Language Server');
    context.subscriptions.push(outputChannel);
  }
  if (!traceOutputChannel) {
    traceOutputChannel = vscode.window.createOutputChannel('Guile Language Server Trace');
    context.subscriptions.push(traceOutputChannel);
  }
}

async function downloadGuileRuntime(context: vscode.ExtensionContext): Promise<string | undefined> {
  if (downloadInProgress) {
    vscode.window.showInformationMessage('guile_cpp runtime download is already in progress.');
    return undefined;
  }
  const target = detectPlatformTarget();
  if (!target) {
    const choice = await vscode.window.showWarningMessage(
      `No prebuilt guile_cpp runtime is available for ${process.platform}/${process.arch}. Please install GNU Guile or configure guileLsp.guilePath.`,
      'Open Settings',
      'Releases Page'
    );
    if (choice === 'Open Settings') {
      await vscode.commands.executeCommand('workbench.action.openSettings', 'guileLsp.guilePath');
    } else if (choice === 'Releases Page') {
      await vscode.env.openExternal(vscode.Uri.parse(DEFAULT_RELEASES_PAGE));
    }
    return undefined;
  }

  ensureOutputChannels(context);
  downloadInProgress = true;
  const config = vscode.workspace.getConfiguration('guileLsp');
  const httpConfig = vscode.workspace.getConfiguration('http');
  const version = getExtensionVersion(context);
  const baseUrl = (config.get<string>('downloadBaseUrl') || '').trim();
  const proxyUrl = (httpConfig.get<string>('proxy') || '').trim();

  try {
    const installedPath = await vscode.window.withProgress(
      {
        location: vscode.ProgressLocation.Notification,
        title: `Downloading guile_cpp v${version} (${target})`,
        cancellable: true,
      },
      async (progress, token) => {
        return downloadAndInstallRuntime({
          storageRoot: context.globalStorageUri.fsPath,
          version,
          target,
          baseUrl: baseUrl || undefined,
          proxyUrl: proxyUrl || undefined,
          log: (line) => outputChannel?.appendLine(line),
          onProgress: (p) => progress.report(p),
          isCancelled: () => token.isCancellationRequested,
        });
      }
    );
    const freshConfig = vscode.workspace.getConfiguration('guileLsp');
    const folders = vscode.workspace.workspaceFolders || [];
    const folderOverrides = folders
      .map((folder) => {
        const fc = vscode.workspace.getConfiguration('guileLsp', folder.uri);
        const val = (fc.inspect<string>('guilePath')?.workspaceFolderValue || '').trim();
        return { fc, val };
      })
      .filter((entry) => entry.val.length > 0);
    const configured =
      (freshConfig.get<string>('guilePath') || '').trim() ||
      (folderOverrides[0]?.val ?? '');
    if (configured.length > 0) {
      const clearChoice = await vscode.window.showInformationMessage(
        `Installed guile_cpp v${version} (${target}), but guileLsp.guilePath is currently set to "${configured}". Clear it to use the downloaded runtime?`,
        'Use Downloaded Runtime',
        'Keep Setting'
      );
      if (clearChoice === 'Use Downloaded Runtime') {
        for (const { fc } of folderOverrides) {
          await fc.update('guilePath', undefined, vscode.ConfigurationTarget.WorkspaceFolder);
        }
        const inspect = freshConfig.inspect<string>('guilePath');
        if (inspect?.workspaceValue !== undefined) {
          await freshConfig.update('guilePath', undefined, vscode.ConfigurationTarget.Workspace);
        }
        if (inspect?.globalValue !== undefined) {
          await freshConfig.update('guilePath', undefined, vscode.ConfigurationTarget.Global);
        }
      }
    } else {
      vscode.window.showInformationMessage(`Installed guile_cpp v${version} (${target}).`);
    }
    return installedPath;
  } catch (err) {
    if (err instanceof DownloadCancelledError) {
      outputChannel?.appendLine('[guile-lsp] Runtime download cancelled by user.');
      return undefined;
    }
    const msg = err instanceof Error ? err.message : String(err);
    outputChannel?.appendLine(`[guile-lsp] Runtime download failed: ${msg}`);
    const choice = await vscode.window.showErrorMessage(
      `Failed to download guile_cpp runtime: ${msg}`,
      'Open Settings',
      'Releases Page'
    );
    if (choice === 'Open Settings') {
      await vscode.commands.executeCommand('workbench.action.openSettings', 'guileLsp.');
    } else if (choice === 'Releases Page') {
      await vscode.env.openExternal(vscode.Uri.parse(DEFAULT_RELEASES_PAGE));
    }
    return undefined;
  } finally {
    downloadInProgress = false;
  }
}

function buildServerOptions(
  context: vscode.ExtensionContext,
  config: vscode.WorkspaceConfiguration,
  workspaceRoot: string | undefined,
  guileBin: string | undefined
):
  | { serverOptions: ServerOptions; command: string; args: string[]; loadPaths: string[] }
  | undefined {
  const configuredServer = (config.get<string>('serverPath') || '').trim();
  const loadPaths = (config.get<string[]>('loadPaths') || [])
    .map((p) => expandWorkspaceVar(p.trim(), workspaceRoot))
    .filter((p) => p.length > 0);

  let command: string;
  const args: string[] = [];

  if (configuredServer.length > 0) {
    const resolved = expandWorkspaceVar(configuredServer, workspaceRoot);
    if (resolved.endsWith('.scm')) {
      if (!guileBin) {
        return undefined;
      }
      command = guileBin;
      args.push('-q', '-L', path.dirname(resolved), '-s', resolved);
    } else {
      command = resolved;
    }
  } else {
    if (!guileBin) {
      return undefined;
    }
    // Prefer bundled pure-Guile server inside extension, falling back to repo ../../lsp/main.scm
    const bundledMain = path.join(context.extensionPath, 'server', 'main.scm');
    const repoLspMain = path.join(context.extensionPath, '..', '..', 'lsp', 'main.scm');
    const serverMain = fs.existsSync(bundledMain) ? bundledMain : repoLspMain;
    const serverDir = path.dirname(serverMain);
    command = guileBin;
    args.push('-q', '-L', serverDir, '-s', serverMain);
  }

  for (const lp of loadPaths) {
    args.push('-L', lp);
  }

  const env: NodeJS.ProcessEnv = { ...process.env };
  if (guileBin) {
    env.GUILE_BIN = guileBin;
  }
  if (!env.GUILE_AUTO_COMPILE) {
    env.GUILE_AUTO_COMPILE = '0';
  }

  const serverOptions: ServerOptions = {
    run: {
      command,
      args,
      transport: TransportKind.stdio,
      options: { cwd: workspaceRoot || context.extensionPath, env },
    },
    debug: {
      command,
      args,
      transport: TransportKind.stdio,
      options: { cwd: workspaceRoot || context.extensionPath, env },
    },
  };

  return { serverOptions, command, args, loadPaths };
}

async function promptMissingGuile(context: vscode.ExtensionContext): Promise<void> {
  const target = detectPlatformTarget();
  const version = getExtensionVersion(context);
  if (target) {
    const choice = await vscode.window.showWarningMessage(
      `Guile executable not found. Download prebuilt guile_cpp v${version} (${target}, ~2 MB) automatically, or configure guileLsp.guilePath?`,
      'Download guile_cpp',
      'Open Settings',
      'Releases Page'
    );
    if (choice === 'Download guile_cpp') {
      const installed = await downloadGuileRuntime(context);
      if (installed) {
        await startClient(context, false);
      }
    } else if (choice === 'Open Settings') {
      await vscode.commands.executeCommand('workbench.action.openSettings', 'guileLsp.guilePath');
    } else if (choice === 'Releases Page') {
      await vscode.env.openExternal(vscode.Uri.parse(DEFAULT_RELEASES_PAGE));
    }
  } else {
    const choice = await vscode.window.showWarningMessage(
      `Guile executable not found (no prebuilt guile_cpp runtime for ${process.platform}/${process.arch}). Install GNU Guile or configure guileLsp.guilePath.`,
      'Open Settings',
      'Releases Page'
    );
    if (choice === 'Open Settings') {
      await vscode.commands.executeCommand('workbench.action.openSettings', 'guileLsp.guilePath');
    } else if (choice === 'Releases Page') {
      await vscode.env.openExternal(vscode.Uri.parse(DEFAULT_RELEASES_PAGE));
    }
  }
}

async function startClient(
  context: vscode.ExtensionContext,
  allowDownloadPrompt = true
): Promise<void> {
  ensureOutputChannels(context);
  const config = vscode.workspace.getConfiguration('guileLsp');
  const workspaceRoot = vscode.workspace.workspaceFolders?.[0]?.uri.fsPath;
  const guileBin = detectGuileBinary(context, config, workspaceRoot);
  const built = buildServerOptions(context, config, workspaceRoot, guileBin);

  if (!built) {
    outputChannel?.appendLine(
      '[guile-lsp] No Guile executable found in guileLsp.guilePath, GUILE_BIN, managed storage, workspace, or PATH.'
    );
    if (allowDownloadPrompt) {
      await promptMissingGuile(context);
    }
    return;
  }

  const { serverOptions, command, args, loadPaths } = built;
  outputChannel?.appendLine(`[guile-lsp] Starting: ${command} ${args.join(' ')}`);

  fileWatcher?.dispose();
  fileWatcher = vscode.workspace.createFileSystemWatcher('**/*.{scm,ss,sld,guile}');

  const clientOptions: LanguageClientOptions = {
    documentSelector: [
      { scheme: 'file', language: 'guile' },
      { scheme: 'file', language: 'scheme' },
      { scheme: 'untitled', language: 'guile' },
      { scheme: 'untitled', language: 'scheme' },
    ],
    initializationOptions: {
      loadPaths,
    },
    synchronize: {
      fileEvents: fileWatcher,
    },
    outputChannel,
    traceOutputChannel,
  };

  client = new LanguageClient(
    'guileLsp',
    'Guile Language Server',
    serverOptions,
    clientOptions
  );

  try {
    await client.start();
    outputChannel?.appendLine('[guile-lsp] Language server started successfully.');
  } catch (err) {
    const msg = err instanceof Error ? err.message : String(err);
    outputChannel?.appendLine(`[guile-lsp] Failed to start language server: ${msg}`);
    await stopClient();
    const target = detectPlatformTarget();
    const actions = target ? ['Download guile_cpp', 'Open Settings'] : ['Open Settings'];
    const choice = await vscode.window.showErrorMessage(
      `Failed to start Guile Language Server (${command}): ${msg}`,
      ...actions
    );
    if (choice === 'Download guile_cpp') {
      const installed = await downloadGuileRuntime(context);
      if (installed) {
        await startClient(context, false);
      }
    } else if (choice === 'Open Settings') {
      await vscode.commands.executeCommand('workbench.action.openSettings', 'guileLsp.');
    }
  }
}

async function stopClient(): Promise<void> {
  if (fileWatcher) {
    fileWatcher.dispose();
    fileWatcher = undefined;
  }
  if (client) {
    const active = client;
    client = undefined;
    try {
      await active.stop(2000);
    } catch {
      // Ignore shutdown timeout
    } finally {
      try {
        await active.dispose();
      } catch {
        // Ignore disposal errors
      }
    }
  }
}

async function restartClient(context: vscode.ExtensionContext, reason: string): Promise<void> {
  if (restartInProgress) {
    return;
  }
  restartInProgress = true;
  try {
    outputChannel?.appendLine(`[guile-lsp] ${reason}`);
    await stopClient();
    await startClient(context);
  } finally {
    restartInProgress = false;
  }
}

export async function activate(context: vscode.ExtensionContext): Promise<void> {
  const restartDisposable = vscode.commands.registerCommand('guileLsp.restartServer', async () => {
    await restartClient(context, 'Restarting Guile Language Server...');
  });
  context.subscriptions.push(restartDisposable);

  const downloadDisposable = vscode.commands.registerCommand('guileLsp.downloadGuile', async () => {
    const installed = await downloadGuileRuntime(context);
    if (installed) {
      await restartClient(context, 'Restarting Guile Language Server with downloaded guile_cpp...');
    }
  });
  context.subscriptions.push(downloadDisposable);

  const cfgDisposable = vscode.workspace.onDidChangeConfiguration(async (e) => {
    if (downloadInProgress) {
      return;
    }
    if (
      e.affectsConfiguration('guileLsp.guilePath') ||
      e.affectsConfiguration('guileLsp.serverPath') ||
      e.affectsConfiguration('guileLsp.loadPaths')
    ) {
      await restartClient(context, 'Configuration changed; restarting Guile Language Server...');
    }
  });
  context.subscriptions.push(cfgDisposable);

  await startClient(context);
}

export async function deactivate(): Promise<void> {
  await stopClient();
}
