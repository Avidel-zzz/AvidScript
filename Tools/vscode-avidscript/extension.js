'use strict';

const cp = require('child_process');
const fs = require('fs');
const http = require('http');
const https = require('https');
const os = require('os');
const path = require('path');
const vscode = require('vscode');

const DEFAULT_UE_BRIDGE_URL = 'http://127.0.0.1:19847';
const DEFAULT_MODULE_ID = 'DefaultWorkspace';
const DEFAULT_STUB_TYPES = ['Actor', 'SceneComponent', 'Pawn', 'Character'];
const DEFAULT_STUB_OUTPUT_PATH = 'Generated/UnrealEngine.g.cs';
const DEFAULT_POLL_INTERVAL_MS = 10000;

const SAFE_DOTNET_ENV = Object.freeze({
  DOTNET_ADD_GLOBAL_TOOLS_TO_PATH: '0',
  DOTNET_NOLOGO: '1',
  DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE: 'true',
  DOTNET_SKIP_WORKLOAD_INTEGRITY_CHECK: '1',
  DOTNET_GENERATE_ASPNET_CERTIFICATE: '0',
});

// Mirrors AvidScriptMcpServer.cs tool name mapping to UE FAvidScriptAiBridge::ExecuteToolRequestJson.
const BRIDGE_TOOL_MAP = Object.freeze({
  avidscript_ue_reflect_query: 'ue_reflect_query',
  ue_reflect_query: 'ue_reflect_query',
  avidscript_generate_stubs: 'generate_stubs',
  generate_stubs: 'generate_stubs',
  avidscript_script_reload: 'script_reload',
  script_reload: 'script_reload',
  avidscript_pie_eval_probe: 'pie_eval_probe',
  pie_eval_probe: 'pie_eval_probe',
  avidscript_runtime_inspect: 'runtime_inspect',
  runtime_inspect: 'runtime_inspect',
});

let activePollTimer = null;

function buildSafeDotnetEnv(baseEnv) {
  return Object.assign({}, baseEnv || process.env, SAFE_DOTNET_ENV);
}

function normalizeBridgeUrl(rawUrl) {
  const trimmed = typeof rawUrl === 'string' ? rawUrl.trim() : '';
  const base = trimmed || DEFAULT_UE_BRIDGE_URL;
  return base.replace(/\/+$/, '');
}

function expandWorkspaceFolder(rawPath, workspaceRoot) {
  if (typeof rawPath !== 'string') {
    return '';
  }
  const trimmed = rawPath.trim();
  if (!trimmed) {
    return '';
  }
  if (workspaceRoot && trimmed.includes('${workspaceFolder}')) {
    return trimmed.replace(/\$\{workspaceFolder\}/g, workspaceRoot);
  }
  return trimmed;
}

function resolveDotnetExecutable(configuredPath, workspaceRoot, platform, homeDir, existsSyncFn) {
  const checkExists = existsSyncFn || fs.existsSync;
  const expanded = expandWorkspaceFolder(configuredPath, workspaceRoot);
  if (expanded) {
    return expanded;
  }
  const plat = platform || process.platform;
  if (plat === 'win32') {
    const home = homeDir || os.homedir();
    if (home) {
      const pinned = path.join(home, '.dotnet', 'dotnet.exe');
      if (checkExists(pinned)) {
        return pinned;
      }
    }
  }
  return 'dotnet';
}

function resolveCompilerDllPath(options) {
  const opts = options || {};
  const checkExists = opts.existsSync || fs.existsSync;
  const workspaceRoots = Array.isArray(opts.workspaceRoots) ? opts.workspaceRoots.filter(Boolean) : [];
  const primaryRoot = workspaceRoots[0] || '';
  const configured = expandWorkspaceFolder(opts.configuredPath, primaryRoot);

  if (configured) {
    if (path.isAbsolute(configured)) {
      return configured;
    }
    if (primaryRoot) {
      return path.resolve(primaryRoot, configured);
    }
    return path.resolve(configured);
  }

  const relativeCandidates = [
    path.join('Plugins', 'AvidScript', 'Tools', 'AvidScript2.Compiler', 'bin', 'Release', 'net8.0', 'AvidScript2.Compiler.dll'),
    path.join('Tools', 'AvidScript2.Compiler', 'bin', 'Release', 'net8.0', 'AvidScript2.Compiler.dll'),
    path.join('Plugins', 'AvidScript', 'Tools', 'AvidScript2.Compiler', 'bin', 'Debug', 'net8.0', 'AvidScript2.Compiler.dll'),
    path.join('Tools', 'AvidScript2.Compiler', 'bin', 'Debug', 'net8.0', 'AvidScript2.Compiler.dll'),
  ];

  for (const root of workspaceRoots) {
    for (const rel of relativeCandidates) {
      const candidate = path.join(root, rel);
      if (checkExists(candidate)) {
        return candidate;
      }
    }
  }

  if (opts.extensionPath) {
    const extCandidates = [
      path.resolve(opts.extensionPath, '..', 'AvidScript2.Compiler', 'bin', 'Release', 'net8.0', 'AvidScript2.Compiler.dll'),
      path.resolve(opts.extensionPath, '..', 'AvidScript2.Compiler', 'bin', 'Debug', 'net8.0', 'AvidScript2.Compiler.dll'),
    ];
    for (const candidate of extCandidates) {
      if (checkExists(candidate)) {
        return candidate;
      }
    }
  }

  return null;
}

function inferPluginWorkingDirectory(compilerDllPath, fallbackCwd, existsSyncFn) {
  const checkExists = existsSyncFn || fs.existsSync;
  if (compilerDllPath) {
    let dir = path.dirname(path.resolve(compilerDllPath));
    for (let i = 0; i < 8; i += 1) {
      if (checkExists(path.join(dir, 'global.json')) || checkExists(path.join(dir, 'AvidScript.uplugin'))) {
        return dir;
      }
      const parent = path.dirname(dir);
      if (parent === dir) {
        break;
      }
      dir = parent;
    }
  }
  if (fallbackCwd) {
    return fallbackCwd;
  }
  return compilerDllPath ? path.dirname(path.resolve(compilerDllPath)) : process.cwd();
}

function shouldAutoCheckFile(fsPath) {
  if (typeof fsPath !== 'string' || !fsPath) {
    return false;
  }
  const normalized = fsPath.replace(/\\/g, '/');
  const lower = normalized.toLowerCase();
  if (!lower.endsWith('.cs')) {
    return false;
  }
  if (lower.endsWith('.g.cs') || lower.endsWith('.build.cs') || lower.endsWith('.target.cs')) {
    return false;
  }
  const excludedSegments = [
    '/generated/',
    '/obj/',
    '/bin/',
    '/intermediate/',
    '/saved/',
    '/.git/',
    '/node_modules/',
    '/tools/avidscript2.compiler/',
    '/tools/avidscript2.compiler.tests/',
  ];
  for (const seg of excludedSegments) {
    if (lower.includes(seg)) {
      return false;
    }
  }
  return true;
}

function parseCompilerOutput(stdoutText) {
  const text = typeof stdoutText === 'string' ? stdoutText.trim() : '';
  if (!text) {
    throw new Error('AvidScript2.Compiler returned empty stdout.');
  }

  let jsonSlice = text;
  if (!jsonSlice.startsWith('{')) {
    const start = text.indexOf('{');
    const end = text.lastIndexOf('}');
    if (start >= 0 && end > start) {
      jsonSlice = text.slice(start, end + 1);
    }
  }

  const parsed = JSON.parse(jsonSlice);
  return {
    success: Boolean(parsed.success),
    wasm_size_bytes: Number(parsed.wasm_size_bytes || 0),
    wasm_sha256: typeof parsed.wasm_sha256 === 'string' ? parsed.wasm_sha256 : '',
    roslyn_ms: Number(parsed.roslyn_ms || 0),
    lower_ms: Number(parsed.lower_ms || 0),
    total_ms: Number(parsed.total_ms || 0),
    defined_functions: Number(parsed.defined_functions || 0),
    gc_types: Number(parsed.gc_types || 0),
    exports: Array.isArray(parsed.exports) ? parsed.exports : [],
    dynamic_ue_classes: Array.isArray(parsed.dynamic_ue_classes) ? parsed.dynamic_ue_classes : [],
    diagnostics: Array.isArray(parsed.diagnostics) ? parsed.diagnostics : [],
  };
}

function mapDiagnosticSeverity(severityStr, vscodeApi) {
  const api = vscodeApi || vscode;
  const sev = String(severityStr || 'Error').trim().toLowerCase();
  if (sev === 'warning') {
    return api.DiagnosticSeverity.Warning;
  }
  if (sev === 'info' || sev === 'information') {
    return api.DiagnosticSeverity.Information;
  }
  if (sev === 'hidden' || sev === 'hint') {
    return api.DiagnosticSeverity.Hint;
  }
  return api.DiagnosticSeverity.Error;
}

function formatDiagnosticLine(diag, displayFile) {
  const file = displayFile || diag.file || 'Script.cs';
  const line = Math.max(1, Number(diag.line) || 1);
  const col = Math.max(1, Number(diag.column) || 1);
  const sevRaw = String(diag.severity || 'Error').trim().toLowerCase();
  const sev = sevRaw === 'warning' ? 'warning' : (sevRaw === 'info' || sevRaw === 'information' ? 'info' : 'error');
  const id = diag.id || 'AVID000';
  const msg = diag.message || 'Compilation diagnostic';
  return `${file}(${line},${col}): ${sev} ${id}: ${msg}`;
}

function resolveDiagnosticFilePath(diagFile, targetPath, targetIsDir, workspaceRoot) {
  const raw = typeof diagFile === 'string' ? diagFile.trim() : '';
  if (raw && path.isAbsolute(raw)) {
    return path.normalize(raw);
  }
  if (!targetIsDir && targetPath) {
    if (!raw || raw.toLowerCase() === 'avidcorelib.cs') {
      return path.resolve(targetPath);
    }
    if (path.basename(raw).toLowerCase() === path.basename(targetPath).toLowerCase()) {
      return path.resolve(targetPath);
    }
    return path.resolve(path.dirname(targetPath), raw);
  }
  if (targetIsDir && targetPath) {
    if (!raw) {
      return path.resolve(targetPath);
    }
    return path.resolve(targetPath, raw);
  }
  if (workspaceRoot && raw) {
    return path.resolve(workspaceRoot, raw);
  }
  return raw ? path.resolve(raw) : '';
}

function buildVsCodeDiagnostics(diagnostics, targetPath, targetIsDir, workspaceRoot, vscodeApi) {
  const api = vscodeApi || vscode;
  const byFile = new Map();
  const list = Array.isArray(diagnostics) ? diagnostics : [];

  for (const item of list) {
    if (!item || typeof item !== 'object') {
      continue;
    }
    const resolvedPath = resolveDiagnosticFilePath(item.file, targetPath, targetIsDir, workspaceRoot);
    if (!resolvedPath) {
      continue;
    }
    const zeroLine = Math.max(0, (Number(item.line) || 1) - 1);
    const zeroCol = Math.max(0, (Number(item.column) || 1) - 1);
    const range = new api.Range(zeroLine, zeroCol, zeroLine, zeroCol + 1);
    const severity = mapDiagnosticSeverity(item.severity, api);
    const message = String(item.message || 'AvidScript diagnostic');
    const diagnostic = new api.Diagnostic(range, message, severity);
    diagnostic.code = item.id || 'AVID';
    diagnostic.source = 'AvidScript';

    if (!byFile.has(resolvedPath)) {
      byFile.set(resolvedPath, []);
    }
    byFile.get(resolvedPath).push(diagnostic);
  }

  return byFile;
}

function resolveBridgeToolName(toolName) {
  const key = String(toolName || '').trim();
  const mapped = BRIDGE_TOOL_MAP[key];
  if (!mapped) {
    throw new Error(`Unsupported AvidScript UE Bridge tool '${key}'.`);
  }
  return mapped;
}

function buildBridgeToolPayload(toolName, params) {
  const canonicalTool = resolveBridgeToolName(toolName);
  const payload = { tool: canonicalTool };
  if (params && typeof params === 'object') {
    for (const [key, value] of Object.entries(params)) {
      if (value !== undefined && key !== 'tool') {
        payload[key] = value;
      }
    }
  }
  return payload;
}

function httpRequestJson(method, urlStr, bodyObj, timeoutMs) {
  return new Promise((resolve, reject) => {
    let parsedUrl;
    try {
      parsedUrl = new URL(urlStr);
    } catch (err) {
      reject(new Error(`Invalid UE Bridge URL '${urlStr}': ${err.message}`));
      return;
    }

    const transport = parsedUrl.protocol === 'https:' ? https : http;
    const bodyText = bodyObj !== undefined && bodyObj !== null ? JSON.stringify(bodyObj) : null;
    const headers = { Accept: 'application/json' };
    if (bodyText !== null) {
      headers['Content-Type'] = 'application/json; charset=utf-8';
      headers['Content-Length'] = Buffer.byteLength(bodyText, 'utf8');
    }

    const req = transport.request(
      {
        protocol: parsedUrl.protocol,
        hostname: parsedUrl.hostname,
        port: parsedUrl.port || (parsedUrl.protocol === 'https:' ? 443 : 80),
        path: `${parsedUrl.pathname}${parsedUrl.search}`,
        method,
        headers,
      },
      (res) => {
        const chunks = [];
        res.on('data', (chunk) => chunks.push(chunk));
        res.on('end', () => {
          const raw = Buffer.concat(chunks).toString('utf8');
          const status = res.statusCode || 0;
          if (status < 200 || status >= 300) {
            reject(new Error(`HTTP ${status} from ${urlStr}: ${raw.slice(0, 300)}`));
            return;
          }
          try {
            resolve(JSON.parse(raw));
          } catch (parseErr) {
            reject(new Error(`Invalid JSON from ${urlStr}: ${parseErr.message}`));
          }
        });
      }
    );

    const effectiveTimeout = typeof timeoutMs === 'number' && timeoutMs > 0 ? timeoutMs : 15000;
    req.setTimeout(effectiveTimeout, () => {
      req.destroy(new Error(`Request to ${urlStr} timed out after ${effectiveTimeout}ms`));
    });
    req.on('error', (err) => {
      reject(new Error(`UE Bridge request failed (${urlStr}): ${err.message}`));
    });

    if (bodyText !== null) {
      req.write(bodyText, 'utf8');
    }
    req.end();
  });
}

function checkBridgeHealth(baseUrl, timeoutMs) {
  const url = `${normalizeBridgeUrl(baseUrl)}/avidscript/health`;
  return httpRequestJson('GET', url, null, timeoutMs || 2500);
}

function invokeBridgeTool(baseUrl, toolName, params, timeoutMs) {
  const url = `${normalizeBridgeUrl(baseUrl)}/avidscript/tool`;
  const payload = buildBridgeToolPayload(toolName, params);
  return httpRequestJson('POST', url, payload, timeoutMs || 20000);
}

function formatHotReloadSummary(result) {
  const res = result || {};
  const moduleId = res.module_id || DEFAULT_MODULE_ID;
  const compileMs = Number(
    res.compile_roundtrip_ms !== undefined ? res.compile_roundtrip_ms : (res.compiler_total_ms || 0)
  );
  const reloadMs = Number(res.reload_ms || 0);
  const classes = Array.isArray(res.registered_classes) ? res.registered_classes : [];
  const structuralTag = res.structural_change ? ' [structural UClass change]' : '';
  const classSummary = classes.length > 0 ? `, UClasses: ${classes.join(', ')}` : '';
  return `AvidScript Hot Reload OK (${moduleId}): compile ${compileMs.toFixed(1)} ms, reload ${reloadMs.toFixed(1)} ms${structuralTag}${classSummary}`;
}

function formatRuntimeInspectReport(result) {
  const res = result || {};
  const modules = Array.isArray(res.modules) ? res.modules : [];
  const liveHandles = Number(res.live_object_handles || 0);
  const lastErr = res.last_runtime_error ? String(res.last_runtime_error) : '(none)';
  let totalClasses = 0;

  const lines = [
    '=== AvidScript 2.2 Live UE Runtime Inspection ===',
    `Initialized: ${Boolean(res.initialized)}`,
    `Live ObjectRegistry Handles: ${liveHandles}`,
    `Last Runtime Error: ${lastErr}`,
    `Loaded Modules (${modules.length}):`,
  ];

  if (modules.length === 0) {
    lines.push('  (no modules currently loaded)');
  } else {
    for (const mod of modules) {
      const modId = mod.module_id || '(unnamed)';
      const classes = Array.isArray(mod.classes) ? mod.classes : [];
      totalClasses += classes.length;
      lines.push(`  - Module '${modId}' (${classes.length} dynamic UClass(es)):`);
      if (classes.length === 0) {
        lines.push('      (no dynamic UClasses)');
      } else {
        for (const cls of classes) {
          const name = cls.name || '(unnamed)';
          const gen = cls.structural_generation !== undefined ? cls.structural_generation : '?';
          const propCount = cls.property_count !== undefined ? cls.property_count : 0;
          const funcCount = cls.function_count !== undefined ? cls.function_count : 0;
          lines.push(`      * ${name} (gen=${gen}, properties=${propCount}, functions=${funcCount})`);
        }
      }
    }
  }

  return {
    text: lines.join('\n'),
    summary: `AvidScript Runtime: ${modules.length} module(s), ${totalClasses} UClass(es), ${liveHandles} live handle(s)`,
    moduleCount: modules.length,
    classCount: totalClasses,
    liveHandles,
  };
}

function formatPortableWorkspacePath(targetPath, workspaceRoot) {
  if (!targetPath) {
    return '';
  }
  if (workspaceRoot) {
    const absTarget = path.resolve(targetPath);
    const absRoot = path.resolve(workspaceRoot);
    const rel = path.relative(absRoot, absTarget);
    if (rel && !rel.startsWith('..') && !path.isAbsolute(rel)) {
      return `\${workspaceFolder}/${rel.replace(/\\/g, '/')}`;
    }
  }
  return targetPath.replace(/\\/g, '/');
}

function buildMcpConfigObject(options) {
  const opts = options || {};
  const checkExists = opts.existsSync || fs.existsSync;
  const workspaceRoot = opts.workspaceRoot || '';
  const ueBridgeUrl = normalizeBridgeUrl(opts.ueBridgeUrl);

  let compilerArg = formatPortableWorkspacePath(opts.compilerDllPath, workspaceRoot);
  if (!compilerArg) {
    const isPluginRoot = workspaceRoot && checkExists(path.join(workspaceRoot, 'AvidScript.uplugin'));
    compilerArg = isPluginRoot
      ? '${workspaceFolder}/Tools/AvidScript2.Compiler/bin/Release/net8.0/AvidScript2.Compiler.dll'
      : '${workspaceFolder}/Plugins/AvidScript/Tools/AvidScript2.Compiler/bin/Release/net8.0/AvidScript2.Compiler.dll';
  }

  const command = opts.configuredDotnetPath && opts.configuredDotnetPath.trim()
    ? opts.configuredDotnetPath.trim()
    : 'dotnet';

  const base = opts.existingConfig && typeof opts.existingConfig === 'object' && !Array.isArray(opts.existingConfig)
    ? Object.assign({}, opts.existingConfig)
    : {};
  const existingServers = base.servers && typeof base.servers === 'object' && !Array.isArray(base.servers)
    ? Object.assign({}, base.servers)
    : {};

  existingServers.avidscript = {
    type: 'stdio',
    command,
    args: [compilerArg, 'mcp', '--ue-url', ueBridgeUrl],
    env: Object.assign({}, SAFE_DOTNET_ENV),
  };

  base.servers = existingServers;
  return base;
}

function runCompilerCheckProcess(dotnetPath, compilerDll, targetPath, cwd) {
  return new Promise((resolve, reject) => {
    cp.execFile(
      dotnetPath,
      [compilerDll, 'check', targetPath],
      {
        cwd,
        env: buildSafeDotnetEnv(process.env),
        maxBuffer: 10 * 1024 * 1024,
        timeout: 30000,
        windowsHide: true,
      },
      (err, stdout, stderr) => {
        const outStr = typeof stdout === 'string' ? stdout : String(stdout || '');
        const errStr = typeof stderr === 'string' ? stderr : String(stderr || '');
        if (outStr.trim()) {
          try {
            const parsed = parseCompilerOutput(outStr);
            resolve({ result: parsed, exitCode: err && typeof err.code === 'number' ? err.code : 0, stderr: errStr });
            return;
          } catch (parseErr) {
            reject(new Error(`Failed to parse AvidScript2.Compiler output: ${parseErr.message}${errStr ? ` | stderr: ${errStr.trim()}` : ''}`));
            return;
          }
        }
        const detail = errStr.trim() || (err ? err.message : 'Unknown compiler failure');
        reject(new Error(`AvidScript2.Compiler failed: ${detail}`));
      }
    );
  });
}

function getWorkspaceRoots() {
  const folders = vscode.workspace.workspaceFolders;
  if (!Array.isArray(folders)) {
    return [];
  }
  return folders.map((f) => f.uri.fsPath);
}

function getConfig() {
  return vscode.workspace.getConfiguration('avidscript');
}

function createDebugAdapterFactory(context, outputChannel) {
  return {
    createDebugAdapterDescriptor(session) {
      const cfg = getConfig();
      const roots = getWorkspaceRoots();
      const primaryRoot = roots[0] || '';
      const configuredDll = (session && session.configuration && session.configuration.compilerDllPath)
        || cfg.get('compilerDllPath', '');
      const compilerDll = resolveCompilerDllPath({
        configuredPath: configuredDll,
        workspaceRoots: roots,
        extensionPath: context.extensionPath,
      });
      if (!compilerDll) {
        const msg = 'AvidScript2.Compiler.dll not found. Build AvidScript2.Compiler or set avidscript.compilerDllPath.';
        outputChannel.appendLine(`[DAP] ERROR: ${msg}`);
        throw new Error(msg);
      }
      const dotnetPath = resolveDotnetExecutable(cfg.get('dotnetPath', ''), primaryRoot);
      const cwd = inferPluginWorkingDirectory(compilerDll, primaryRoot);
      const env = buildSafeDotnetEnv(process.env);
      outputChannel.appendLine(`[DAP] Launching: ${dotnetPath} "${compilerDll}" dap (cwd: ${cwd})`);
      return new vscode.DebugAdapterExecutable(dotnetPath, [compilerDll, 'dap'], { cwd, env });
    },
  };
}

function createDebugConfigurationProvider() {
  return {
    resolveDebugConfiguration(_folder, config) {
      const resolved = Object.assign({}, config || {});
      if (!resolved.type && !resolved.request && !resolved.name) {
        const editor = vscode.window.activeTextEditor;
        if (editor && editor.document && editor.document.languageId === 'csharp') {
          resolved.type = 'avidscript';
          resolved.request = 'launch';
          resolved.name = 'AvidScript 2.2: Debug Active C# Script';
          resolved.file = editor.document.uri.fsPath;
          resolved.export = 'main';
        }
      }
      if (!resolved.export) {
        resolved.export = 'main';
      }
      if (!resolved.file && !resolved.source) {
        vscode.window.showErrorMessage('AvidScript Debugger requires a "file" (.cs path) or inline "source" attribute.');
        return undefined;
      }
      return resolved;
    },
  };
}

function activate(context) {
  const outputChannel = vscode.window.createOutputChannel('AvidScript 2.2');
  const diagnosticCollection = vscode.languages.createDiagnosticCollection('avidscript');
  const statusBarItem = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Right, 100);
  statusBarItem.command = 'avidscript.inspectRuntime';
  statusBarItem.text = '$(sync~spin) AvidScript UE: Checking...';
  statusBarItem.tooltip = 'Checking Unreal Engine 5.8 Editor AvidScript HTTP Bridge...';
  statusBarItem.show();

  const applyBridgeStatus = (connected, detailText) => {
    const url = normalizeBridgeUrl(getConfig().get('ueBridgeUrl', DEFAULT_UE_BRIDGE_URL));
    if (connected) {
      statusBarItem.text = '$(plug) AvidScript UE: Connected';
      statusBarItem.tooltip = `UE 5.8 AvidScript Bridge online at ${url}${detailText ? ` (${detailText})` : ''}. Click to inspect runtime.`;
    } else {
      statusBarItem.text = '$(debug-disconnect) AvidScript UE: Offline';
      statusBarItem.tooltip = `UE 5.8 AvidScript Bridge offline at ${url}${detailText ? ` (${detailText})` : ''}. Click to retry runtime inspection.`;
    }
  };

  const refreshBridgeStatus = async () => {
    const url = normalizeBridgeUrl(getConfig().get('ueBridgeUrl', DEFAULT_UE_BRIDGE_URL));
    try {
      const health = await checkBridgeHealth(url, 2500);
      if (health && health.ok) {
        const info = [health.service, health.version].filter(Boolean).join(' v');
        applyBridgeStatus(true, info);
        return true;
      }
      applyBridgeStatus(false, 'unhealthy response');
      return false;
    } catch (_err) {
      applyBridgeStatus(false, 'unreachable');
      return false;
    }
  };

  const restartStatusPolling = () => {
    if (activePollTimer) {
      clearInterval(activePollTimer);
      activePollTimer = null;
    }
    const intervalMs = Number(getConfig().get('statusPollIntervalMs', DEFAULT_POLL_INTERVAL_MS));
    if (intervalMs > 0) {
      activePollTimer = setInterval(() => {
        refreshBridgeStatus().catch(() => {});
      }, intervalMs);
      if (typeof activePollTimer.unref === 'function') {
        activePollTimer.unref();
      }
    }
  };

  const runOfflineCheck = async (targetPath, options) => {
    const opts = options || {};
    const cfg = getConfig();
    const roots = getWorkspaceRoots();
    const primaryRoot = roots[0] || '';
    const compilerDll = resolveCompilerDllPath({
      configuredPath: cfg.get('compilerDllPath', ''),
      workspaceRoots: roots,
      extensionPath: context.extensionPath,
    });
    if (!compilerDll) {
      const msg = 'AvidScript2.Compiler.dll not found. Build Tools/AvidScript2.Compiler or configure avidscript.compilerDllPath.';
      outputChannel.appendLine(`[Check] ERROR: ${msg}`);
      if (!opts.silent) {
        vscode.window.showErrorMessage(msg);
      }
      return null;
    }

    const dotnetPath = resolveDotnetExecutable(cfg.get('dotnetPath', ''), primaryRoot);
    const cwd = inferPluginWorkingDirectory(compilerDll, primaryRoot);
    let targetIsDir = false;
    try {
      targetIsDir = fs.statSync(targetPath).isDirectory();
    } catch (_err) {
      targetIsDir = false;
    }

    outputChannel.appendLine(`[Check] Running: ${dotnetPath} "${compilerDll}" check "${targetPath}"`);
    try {
      const { result } = await runCompilerCheckProcess(dotnetPath, compilerDll, targetPath, cwd);
      const diagMap = buildVsCodeDiagnostics(result.diagnostics, targetPath, targetIsDir, primaryRoot, vscode);

      if (targetIsDir) {
        diagnosticCollection.clear();
      } else {
        diagnosticCollection.delete(vscode.Uri.file(path.resolve(targetPath)));
      }

      for (const [filePath, diags] of diagMap.entries()) {
        diagnosticCollection.set(vscode.Uri.file(filePath), diags);
      }

      for (const d of result.diagnostics) {
        const resolvedFile = resolveDiagnosticFilePath(d.file, targetPath, targetIsDir, primaryRoot);
        outputChannel.appendLine(formatDiagnosticLine(d, resolvedFile || d.file));
      }

      const diagCount = result.diagnostics.length;
      if (result.success) {
        const kb = (result.wasm_size_bytes / 1024).toFixed(1);
        const clsCount = result.dynamic_ue_classes.length;
        const summary = `AvidScript Check OK: ${diagCount} diagnostic(s), ${result.total_ms.toFixed(1)} ms, ${kb} KB WasmGC, ${clsCount} UClass(es)`;
        outputChannel.appendLine(`[Check] ${summary}`);
        if (!opts.silent) {
          vscode.window.showInformationMessage(summary);
        }
      } else {
        const codes = Array.from(new Set(result.diagnostics.map((d) => d.id).filter(Boolean))).slice(0, 6);
        const codeHint = codes.length > 0 ? ` (${codes.join(', ')})` : '';
        const summary = `AvidScript Check failed: ${diagCount} diagnostic(s)${codeHint}`;
        outputChannel.appendLine(`[Check] ${summary}`);
        if (!opts.silent) {
          vscode.window.showWarningMessage(summary);
        }
      }
      return result;
    } catch (err) {
      const msg = err && err.message ? err.message : String(err);
      outputChannel.appendLine(`[Check] ERROR: ${msg}`);
      if (!opts.silent) {
        vscode.window.showErrorMessage(msg);
      }
      return null;
    }
  };

  // Command 1: avidscript.checkOffline
  const checkOfflineCmd = vscode.commands.registerCommand('avidscript.checkOffline', async (resourceUri) => {
    let targetPath = resourceUri && resourceUri.fsPath ? resourceUri.fsPath : '';
    if (!targetPath) {
      const editor = vscode.window.activeTextEditor;
      if (editor && editor.document && !editor.document.isUntitled) {
        if (editor.document.isDirty) {
          await editor.document.save();
        }
        targetPath = editor.document.uri.fsPath;
      }
    }
    if (!targetPath) {
      const roots = getWorkspaceRoots();
      targetPath = roots[0] || '';
    }
    if (!targetPath) {
      vscode.window.showWarningMessage('Open a C# script or workspace folder before running AvidScript Offline Check.');
      return null;
    }
    return runOfflineCheck(targetPath, { silent: false });
  });

  // Command 2: avidscript.hotReloadUe
  const hotReloadCmd = vscode.commands.registerCommand('avidscript.hotReloadUe', async () => {
    const editor = vscode.window.activeTextEditor;
    if (!editor || !editor.document) {
      vscode.window.showWarningMessage('Open an AvidScript C# file before running Hot Reload in Unreal Editor.');
      return null;
    }
    const doc = editor.document;
    if (!doc.fileName.toLowerCase().endsWith('.cs') && doc.languageId !== 'csharp') {
      vscode.window.showWarningMessage('Active editor is not a C# (.cs) file.');
      return null;
    }
    if (!doc.isUntitled && doc.isDirty) {
      await doc.save();
    }

    const cfg = getConfig();
    const bridgeUrl = normalizeBridgeUrl(cfg.get('ueBridgeUrl', DEFAULT_UE_BRIDGE_URL));
    const moduleId = String(cfg.get('moduleId', DEFAULT_MODULE_ID) || DEFAULT_MODULE_ID);
    const fileName = !doc.isUntitled && doc.fileName ? path.basename(doc.fileName) : 'Script.cs';
    const source = doc.getText();
    const roots = getWorkspaceRoots();
    const primaryRoot = roots[0] || '';

    outputChannel.appendLine(`[HotReload] POST ${bridgeUrl}/avidscript/tool (tool=script_reload, module_id=${moduleId}, file=${fileName})`);
    try {
      const resp = await invokeBridgeTool(bridgeUrl, 'avidscript_script_reload', {
        module_id: moduleId,
        file_name: fileName,
        source,
      });
      applyBridgeStatus(true);

      if (!doc.isUntitled) {
        const targetFsPath = doc.uri.fsPath;
        diagnosticCollection.delete(vscode.Uri.file(path.resolve(targetFsPath)));
        if (Array.isArray(resp.diagnostics) && resp.diagnostics.length > 0) {
          const diagMap = buildVsCodeDiagnostics(resp.diagnostics, targetFsPath, false, primaryRoot, vscode);
          for (const [fp, list] of diagMap.entries()) {
            diagnosticCollection.set(vscode.Uri.file(fp), list);
          }
          for (const d of resp.diagnostics) {
            outputChannel.appendLine(formatDiagnosticLine(d, targetFsPath));
          }
        }
      }

      if (resp && resp.ok) {
        const msg = formatHotReloadSummary(resp);
        outputChannel.appendLine(`[HotReload] ${msg}`);
        vscode.window.showInformationMessage(msg);
      } else {
        const errMsg = (resp && resp.error) || 'Unreal Editor script reload failed.';
        outputChannel.appendLine(`[HotReload] FAILED: ${errMsg}`);
        vscode.window.showErrorMessage(`AvidScript Hot Reload failed: ${errMsg}`);
      }
      return resp;
    } catch (err) {
      applyBridgeStatus(false, 'unreachable');
      const msg = err && err.message ? err.message : String(err);
      outputChannel.appendLine(`[HotReload] ERROR: ${msg}`);
      vscode.window.showErrorMessage(`AvidScript Hot Reload failed: ${msg}`);
      return null;
    }
  });

  // Command 3: avidscript.generateStubs
  const generateStubsCmd = vscode.commands.registerCommand('avidscript.generateStubs', async () => {
    const cfg = getConfig();
    const bridgeUrl = normalizeBridgeUrl(cfg.get('ueBridgeUrl', DEFAULT_UE_BRIDGE_URL));
    const configuredTypes = cfg.get('stubTypes', DEFAULT_STUB_TYPES);
    const defaultTypes = Array.isArray(configuredTypes) && configuredTypes.length > 0
      ? configuredTypes
      : DEFAULT_STUB_TYPES;

    const input = await vscode.window.showInputBox({
      title: 'AvidScript: Generate UE C# Reflection Stubs',
      prompt: 'Enter comma-separated Unreal Engine class names to generate strongly-typed C# stubs for',
      value: defaultTypes.join(', '),
      ignoreFocusOut: true,
    });
    if (input === undefined) {
      return null;
    }
    const types = input
      .split(',')
      .map((s) => s.trim())
      .filter(Boolean);
    if (types.length === 0) {
      vscode.window.showWarningMessage('No Unreal Engine class names provided.');
      return null;
    }

    outputChannel.appendLine(`[GenerateStubs] POST ${bridgeUrl}/avidscript/tool (tool=generate_stubs, types=[${types.join(', ')}])`);
    try {
      const resp = await invokeBridgeTool(bridgeUrl, 'avidscript_generate_stubs', { types });
      applyBridgeStatus(true);

      if (!resp || !resp.ok || typeof resp.csharp_source !== 'string') {
        const errMsg = (resp && resp.error) || 'UE Bridge did not return csharp_source.';
        outputChannel.appendLine(`[GenerateStubs] FAILED: ${errMsg}`);
        vscode.window.showErrorMessage(`AvidScript Generate Stubs failed: ${errMsg}`);
        return resp;
      }

      const roots = getWorkspaceRoots();
      if (roots.length > 0) {
        const relOut = String(cfg.get('stubOutputPath', DEFAULT_STUB_OUTPUT_PATH) || DEFAULT_STUB_OUTPUT_PATH);
        const outPath = path.isAbsolute(relOut) ? relOut : path.resolve(roots[0], relOut);
        fs.mkdirSync(path.dirname(outPath), { recursive: true });
        fs.writeFileSync(outPath, resp.csharp_source, 'utf8');
        const msg = `Generated UE C# stubs for ${types.length} class(es) (${resp.csharp_source.length} chars) -> ${outPath}`;
        outputChannel.appendLine(`[GenerateStubs] ${msg}`);
        const choice = await vscode.window.showInformationMessage(msg, 'Open File');
        if (choice === 'Open File') {
          const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(outPath));
          await vscode.window.showTextDocument(doc);
        }
        return { ok: true, outputPath: outPath, types, length: resp.csharp_source.length };
      }

      const untitled = await vscode.workspace.openTextDocument({
        language: 'csharp',
        content: resp.csharp_source,
      });
      await vscode.window.showTextDocument(untitled);
      vscode.window.showInformationMessage(`Generated UE C# stubs for ${types.length} class(es) in untitled buffer.`);
      return { ok: true, outputPath: null, types, length: resp.csharp_source.length };
    } catch (err) {
      applyBridgeStatus(false, 'unreachable');
      const msg = err && err.message ? err.message : String(err);
      outputChannel.appendLine(`[GenerateStubs] ERROR: ${msg}`);
      vscode.window.showErrorMessage(`AvidScript Generate Stubs failed: ${msg}`);
      return null;
    }
  });

  // Command 4: avidscript.inspectRuntime
  const inspectRuntimeCmd = vscode.commands.registerCommand('avidscript.inspectRuntime', async () => {
    const cfg = getConfig();
    const bridgeUrl = normalizeBridgeUrl(cfg.get('ueBridgeUrl', DEFAULT_UE_BRIDGE_URL));
    outputChannel.appendLine(`[InspectRuntime] POST ${bridgeUrl}/avidscript/tool (tool=runtime_inspect)`);
    try {
      const resp = await invokeBridgeTool(bridgeUrl, 'avidscript_runtime_inspect', {});
      applyBridgeStatus(true);

      if (!resp || !resp.ok) {
        const errMsg = (resp && resp.error) || 'runtime_inspect returned failure.';
        outputChannel.appendLine(`[InspectRuntime] FAILED: ${errMsg}`);
        vscode.window.showErrorMessage(`AvidScript Inspect Runtime failed: ${errMsg}`);
        return resp;
      }

      const report = formatRuntimeInspectReport(resp);
      outputChannel.appendLine(report.text);
      outputChannel.show(true);
      vscode.window.showInformationMessage(report.summary);
      return resp;
    } catch (err) {
      applyBridgeStatus(false, 'unreachable');
      const msg = err && err.message ? err.message : String(err);
      outputChannel.appendLine(`[InspectRuntime] ERROR: ${msg}`);
      vscode.window.showErrorMessage(`AvidScript Inspect Runtime failed: ${msg}`);
      return null;
    }
  });

  // Command 5: avidscript.writeMcpConfig
  const writeMcpConfigCmd = vscode.commands.registerCommand('avidscript.writeMcpConfig', async () => {
    const roots = getWorkspaceRoots();
    if (roots.length === 0) {
      vscode.window.showWarningMessage('Open a workspace folder before writing .vscode/mcp.json.');
      return null;
    }
    const workspaceRoot = roots[0];
    const cfg = getConfig();
    const compilerDll = resolveCompilerDllPath({
      configuredPath: cfg.get('compilerDllPath', ''),
      workspaceRoots: roots,
    });
    const mcpPath = path.join(workspaceRoot, '.vscode', 'mcp.json');
    let existingConfig = null;
    if (fs.existsSync(mcpPath)) {
      try {
        existingConfig = JSON.parse(fs.readFileSync(mcpPath, 'utf8'));
      } catch (err) {
        outputChannel.appendLine(`[MCP] Warning: existing ${mcpPath} is not valid JSON (${err.message}); overwriting.`);
      }
    }

    const mcpObj = buildMcpConfigObject({
      compilerDllPath: compilerDll,
      workspaceRoot,
      configuredDotnetPath: cfg.get('dotnetPath', ''),
      ueBridgeUrl: cfg.get('ueBridgeUrl', DEFAULT_UE_BRIDGE_URL),
      existingConfig,
    });

    fs.mkdirSync(path.dirname(mcpPath), { recursive: true });
    fs.writeFileSync(mcpPath, `${JSON.stringify(mcpObj, null, 2)}\n`, 'utf8');
    outputChannel.appendLine(`[MCP] Wrote AI-Native MCP configuration to ${mcpPath}`);
    const choice = await vscode.window.showInformationMessage(
      `AvidScript MCP config written to ${mcpPath}`,
      'Open mcp.json'
    );
    if (choice === 'Open mcp.json') {
      const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(mcpPath));
      await vscode.window.showTextDocument(doc);
    }
    return { path: mcpPath, config: mcpObj };
  });

  // Auto-check on save
  const saveListener = vscode.workspace.onDidSaveTextDocument((document) => {
    if (!document || document.isUntitled) {
      return;
    }
    if (!getConfig().get('autoCheckOnSave', true)) {
      return;
    }
    if (!shouldAutoCheckFile(document.uri.fsPath)) {
      return;
    }
    runOfflineCheck(document.uri.fsPath, { silent: true }).catch((err) => {
      outputChannel.appendLine(`[AutoCheck] ERROR: ${err && err.message ? err.message : String(err)}`);
    });
  });

  // React to config updates
  const configListener = vscode.workspace.onDidChangeConfiguration((evt) => {
    if (evt.affectsConfiguration('avidscript.ueBridgeUrl')) {
      refreshBridgeStatus().catch(() => {});
    }
    if (evt.affectsConfiguration('avidscript.statusPollIntervalMs')) {
      restartStatusPolling();
    }
  });

  // DAP registrations
  const dapFactoryReg = vscode.debug.registerDebugAdapterDescriptorFactory(
    'avidscript',
    createDebugAdapterFactory(context, outputChannel)
  );
  const dapConfigProviderReg = vscode.debug.registerDebugConfigurationProvider(
    'avidscript',
    createDebugConfigurationProvider()
  );

  const pollTimerDisposable = {
    dispose() {
      if (activePollTimer) {
        clearInterval(activePollTimer);
        activePollTimer = null;
      }
    },
  };

  context.subscriptions.push(
    outputChannel,
    diagnosticCollection,
    statusBarItem,
    pollTimerDisposable,
    checkOfflineCmd,
    hotReloadCmd,
    generateStubsCmd,
    inspectRuntimeCmd,
    writeMcpConfigCmd,
    saveListener,
    configListener,
    dapFactoryReg,
    dapConfigProviderReg
  );

  refreshBridgeStatus().catch(() => {});
  restartStatusPolling();

  return {
    refreshBridgeStatus,
    runOfflineCheck,
  };
}

function deactivate() {
  if (activePollTimer) {
    clearInterval(activePollTimer);
    activePollTimer = null;
  }
}

module.exports = {
  activate,
  deactivate,
  // Pure & testable helpers exported for automated verification
  SAFE_DOTNET_ENV,
  BRIDGE_TOOL_MAP,
  buildSafeDotnetEnv,
  normalizeBridgeUrl,
  resolveDotnetExecutable,
  resolveCompilerDllPath,
  inferPluginWorkingDirectory,
  shouldAutoCheckFile,
  parseCompilerOutput,
  mapDiagnosticSeverity,
  formatDiagnosticLine,
  resolveDiagnosticFilePath,
  buildVsCodeDiagnostics,
  resolveBridgeToolName,
  buildBridgeToolPayload,
  httpRequestJson,
  checkBridgeHealth,
  invokeBridgeTool,
  formatHotReloadSummary,
  formatRuntimeInspectReport,
  formatPortableWorkspacePath,
  buildMcpConfigObject,
};
