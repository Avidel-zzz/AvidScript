import assert from 'node:assert/strict';
import fs from 'node:fs';
import http from 'node:http';
import Module from 'node:module';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import zlib from 'node:zlib';

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const EXT_DIR = __dirname;
const PKG_PATH = path.join(EXT_DIR, 'package.json');
const EXT_JS_PATH = path.join(EXT_DIR, 'extension.js');
const VSIX_PATH = path.join(EXT_DIR, 'dist', 'avidscript-ue-2.2.0.vsix');

// Pure-Node ZIP reader (zero external dependencies) for OPC .vsix verification
function readZipArchive(zipBuffer) {
  assert.ok(zipBuffer.length >= 22, 'VSIX buffer too small to be a valid ZIP');
  assert.equal(zipBuffer.readUInt32LE(0), 0x04034b50, 'VSIX must begin with ZIP Local File Header signature (PK\\x03\\x04)');

  // Locate End of Central Directory (EOCD)
  let eocdOffset = -1;
  const minOffset = Math.max(0, zipBuffer.length - 65557);
  for (let i = zipBuffer.length - 22; i >= minOffset; i -= 1) {
    if (zipBuffer.readUInt32LE(i) === 0x06054b50) {
      eocdOffset = i;
      break;
    }
  }
  assert.ok(eocdOffset >= 0, 'ZIP End of Central Directory (EOCD) not found');

  const totalEntries = zipBuffer.readUInt16LE(eocdOffset + 10);
  const cdSize = zipBuffer.readUInt32LE(eocdOffset + 12);
  const cdOffset = zipBuffer.readUInt32LE(eocdOffset + 16);
  assert.ok(cdOffset + cdSize <= eocdOffset, 'Central Directory bounds invalid');

  const entries = new Map();
  let ptr = cdOffset;
  for (let idx = 0; idx < totalEntries; idx += 1) {
    assert.equal(zipBuffer.readUInt32LE(ptr), 0x02014b50, `Invalid Central Directory entry signature at index ${idx}`);
    const method = zipBuffer.readUInt16LE(ptr + 10);
    const compressedSize = zipBuffer.readUInt32LE(ptr + 20);
    const uncompressedSize = zipBuffer.readUInt32LE(ptr + 24);
    const nameLen = zipBuffer.readUInt16LE(ptr + 28);
    const extraLen = zipBuffer.readUInt16LE(ptr + 30);
    const commentLen = zipBuffer.readUInt16LE(ptr + 32);
    const localHeaderOffset = zipBuffer.readUInt32LE(ptr + 42);
    const name = zipBuffer.subarray(ptr + 46, ptr + 46 + nameLen).toString('utf8');
    ptr += 46 + nameLen + extraLen + commentLen;

    assert.equal(zipBuffer.readUInt32LE(localHeaderOffset), 0x04034b50, `Invalid Local File Header for ${name}`);
    const localNameLen = zipBuffer.readUInt16LE(localHeaderOffset + 26);
    const localExtraLen = zipBuffer.readUInt16LE(localHeaderOffset + 28);
    const dataStart = localHeaderOffset + 30 + localNameLen + localExtraLen;
    const rawData = zipBuffer.subarray(dataStart, dataStart + compressedSize);

    let data;
    if (method === 0) {
      data = Buffer.from(rawData);
    } else if (method === 8) {
      data = zlib.inflateRawSync(rawData);
    } else {
      throw new Error(`Unsupported ZIP compression method ${method} for entry ${name}`);
    }
    assert.equal(data.length, uncompressedSize, `Uncompressed size mismatch for ${name}`);
    entries.set(name, data);
  }
  return entries;
}

// Faithful mock of the VS Code Extension Host API
function createMockVscode(initialState = {}) {
  const state = {
    config: Object.assign(
      {
        compilerDllPath: '',
        ueBridgeUrl: 'http://127.0.0.1:19847',
        autoCheckOnSave: true,
        dotnetPath: '',
        moduleId: 'DefaultWorkspace',
        stubTypes: ['Actor', 'SceneComponent', 'Pawn', 'Character'],
        stubOutputPath: 'Generated/UnrealEngine.g.cs',
        statusPollIntervalMs: 0,
      },
      initialState.config || {}
    ),
    workspaceFolders: initialState.workspaceFolders || [],
    activeTextEditor: initialState.activeTextEditor || null,
    inputBoxResponse: undefined,
    messageChoiceResponse: undefined,
    commands: new Map(),
    dapFactories: new Map(),
    dapProviders: new Map(),
    saveListeners: [],
    configListeners: [],
    outputLines: [],
    outputShown: false,
    infoMessages: [],
    warnMessages: [],
    errorMessages: [],
    openedDocs: [],
    statusBarItems: [],
    diagnosticCollections: [],
  };

  class Range {
    constructor(startLine, startChar, endLine, endChar) {
      this.start = { line: startLine, character: startChar };
      this.end = { line: endLine, character: endChar };
    }
  }

  class Diagnostic {
    constructor(range, message, severity) {
      this.range = range;
      this.message = message;
      this.severity = severity;
      this.code = undefined;
      this.source = undefined;
    }
  }

  class DebugAdapterExecutable {
    constructor(command, args, options) {
      this.command = command;
      this.args = args || [];
      this.options = options || {};
    }
  }

  const Uri = {
    file(fsPath) {
      const normalized = path.resolve(fsPath);
      return { scheme: 'file', fsPath: normalized, path: normalized.replace(/\\/g, '/'), toString: () => `file://${normalized.replace(/\\/g, '/')}` };
    },
  };

  const DiagnosticSeverity = { Error: 0, Warning: 1, Information: 2, Hint: 3 };
  const StatusBarAlignment = { Left: 1, Right: 2 };

  const vscodeApi = {
    Range,
    Diagnostic,
    DebugAdapterExecutable,
    Uri,
    DiagnosticSeverity,
    StatusBarAlignment,
    window: {
      get activeTextEditor() {
        return state.activeTextEditor;
      },
      createOutputChannel(name) {
        const ch = {
          name,
          disposed: false,
          appendLine(line) {
            state.outputLines.push(String(line));
          },
          show() {
            state.outputShown = true;
          },
          dispose() {
            this.disposed = true;
          },
        };
        return ch;
      },
      createStatusBarItem(alignment, priority) {
        const item = {
          alignment,
          priority,
          text: '',
          tooltip: '',
          command: undefined,
          visible: false,
          disposed: false,
          show() {
            this.visible = true;
          },
          hide() {
            this.visible = false;
          },
          dispose() {
            this.disposed = true;
          },
        };
        state.statusBarItems.push(item);
        return item;
      },
      async showInformationMessage(msg, ...items) {
        state.infoMessages.push({ msg, items });
        return state.messageChoiceResponse;
      },
      async showWarningMessage(msg, ...items) {
        state.warnMessages.push({ msg, items });
        return state.messageChoiceResponse;
      },
      async showErrorMessage(msg, ...items) {
        state.errorMessages.push({ msg, items });
        return state.messageChoiceResponse;
      },
      async showInputBox(opts) {
        return state.inputBoxResponse !== undefined ? state.inputBoxResponse : opts.value;
      },
      async showTextDocument(doc) {
        state.openedDocs.push(doc);
        return { document: doc };
      },
    },
    languages: {
      createDiagnosticCollection(name) {
        const entries = new Map();
        const col = {
          name,
          disposed: false,
          set(uri, diags) {
            entries.set(uri.fsPath, diags);
          },
          delete(uri) {
            entries.delete(uri.fsPath);
          },
          clear() {
            entries.clear();
          },
          get(uri) {
            return entries.get(uri.fsPath);
          },
          all() {
            return entries;
          },
          dispose() {
            this.disposed = true;
            entries.clear();
          },
        };
        state.diagnosticCollections.push(col);
        return col;
      },
    },
    commands: {
      registerCommand(id, handler) {
        state.commands.set(id, handler);
        return {
          disposed: false,
          dispose() {
            this.disposed = true;
            state.commands.delete(id);
          },
        };
      },
      executeCommand(id, ...args) {
        const fn = state.commands.get(id);
        assert.ok(fn, `Command '${id}' is not registered`);
        return fn(...args);
      },
    },
    debug: {
      registerDebugAdapterDescriptorFactory(type, factory) {
        state.dapFactories.set(type, factory);
        return {
          disposed: false,
          dispose() {
            this.disposed = true;
            state.dapFactories.delete(type);
          },
        };
      },
      registerDebugConfigurationProvider(type, provider) {
        state.dapProviders.set(type, provider);
        return {
          disposed: false,
          dispose() {
            this.disposed = true;
            state.dapProviders.delete(type);
          },
        };
      },
    },
    workspace: {
      get workspaceFolders() {
        return state.workspaceFolders;
      },
      getConfiguration(section) {
        assert.equal(section, 'avidscript');
        return {
          get(key, defaultValue) {
            return Object.prototype.hasOwnProperty.call(state.config, key)
              ? state.config[key]
              : defaultValue;
          },
        };
      },
      onDidSaveTextDocument(listener) {
        state.saveListeners.push(listener);
        return {
          disposed: false,
          dispose() {
            this.disposed = true;
          },
        };
      },
      onDidChangeConfiguration(listener) {
        state.configListeners.push(listener);
        return {
          disposed: false,
          dispose() {
            this.disposed = true;
          },
        };
      },
      async openTextDocument(target) {
        return target;
      },
    },
  };

  return { vscodeApi, state };
}

function loadExtensionWithMockVscode(mockVscode) {
  const originalLoad = Module._load;
  const resolvedExtPath = require.resolve(EXT_JS_PATH);
  delete require.cache[resolvedExtPath];

  Module._load = function patchedLoad(request, parent, isMain) {
    if (request === 'vscode') {
      return mockVscode;
    }
    return originalLoad.call(this, request, parent, isMain);
  };
  try {
    return require(EXT_JS_PATH);
  } finally {
    Module._load = originalLoad;
  }
}

const require = Module.createRequire(import.meta.url);
const tests = [];
function test(name, fn) {
  tests.push({ name, fn });
}

// 1. package.json manifest & schema validation
test('package.json manifest schema, commands, debugger, settings, and $avidscript problemMatcher', () => {
  const pkg = JSON.parse(fs.readFileSync(PKG_PATH, 'utf8'));
  assert.equal(pkg.name, 'avidscript-ue');
  assert.equal(pkg.displayName, 'AvidScript 2.2 for Unreal Engine');
  assert.equal(pkg.version, '2.2.0');
  assert.equal(pkg.publisher, 'avidscript');
  assert.equal(pkg.engines.vscode, '^1.85.0');
  assert.equal(pkg.main, './extension.js');
  assert.equal(pkg.icon, 'media/icon.png');
  assert.ok(fs.existsSync(path.join(EXT_DIR, pkg.icon)), 'Icon file referenced by package.json must exist');

  // Debugger contributions
  assert.ok(Array.isArray(pkg.contributes.debuggers) && pkg.contributes.debuggers.length === 1);
  const dbg = pkg.contributes.debuggers[0];
  assert.equal(dbg.type, 'avidscript');
  assert.equal(dbg.label, 'AvidScript 2.2 WasmGC Debugger');
  assert.ok(dbg.configurationAttributes.launch.properties.file);
  assert.ok(dbg.configurationAttributes.launch.properties.export);
  assert.equal(dbg.initialConfigurations[0].type, 'avidscript');
  assert.equal(dbg.initialConfigurations[0].request, 'launch');
  assert.equal(dbg.initialConfigurations[0].export, 'main');
  assert.ok(pkg.contributes.breakpoints.some((b) => b.language === 'csharp'));

  // All 5 required commands
  const expectedCommands = [
    'avidscript.checkOffline',
    'avidscript.hotReloadUe',
    'avidscript.generateStubs',
    'avidscript.inspectRuntime',
    'avidscript.writeMcpConfig',
  ];
  const actualCommands = pkg.contributes.commands.map((c) => c.command);
  assert.deepEqual(actualCommands, expectedCommands);

  // Configuration settings
  const props = pkg.contributes.configuration.properties;
  assert.ok(props['avidscript.compilerDllPath']);
  assert.equal(props['avidscript.ueBridgeUrl'].default, 'http://127.0.0.1:19847');
  assert.equal(props['avidscript.autoCheckOnSave'].default, true);

  // Problem matcher $avidscript regex verification against CS* and AVID001-AVID006
  const matcher = pkg.contributes.problemMatchers.find((m) => m.name === 'avidscript');
  assert.ok(matcher, '$avidscript problemMatcher must exist');
  const re = new RegExp(matcher.pattern.regexp);
  const avidMatch = re.exec('Gameplay/HeroActor.cs(14,9): error AVID001: [UClass] must inherit from AvidActor.');
  assert.ok(avidMatch, 'problemMatcher should match AVID001 error line');
  assert.equal(avidMatch[matcher.pattern.file], 'Gameplay/HeroActor.cs');
  assert.equal(avidMatch[matcher.pattern.line], '14');
  assert.equal(avidMatch[matcher.pattern.column], '9');
  assert.equal(avidMatch[matcher.pattern.severity], 'error');
  assert.equal(avidMatch[matcher.pattern.code], 'AVID001');

  const csMatch = re.exec('HeroActor.cs(22,17): warning CS0168: Unused local variable.');
  assert.ok(csMatch, 'problemMatcher should match CS* warning line');
  assert.equal(csMatch[matcher.pattern.code], 'CS0168');
  assert.equal(csMatch[matcher.pattern.severity], 'warning');
});

// 2. Pure helpers: env, path resolution, auto-check filters, diagnostic parsing, bridge payloads
test('Pure helpers: safe .NET env, compiler discovery, auto-check filters, diagnostic & bridge helpers', () => {
  const { vscodeApi } = createMockVscode();
  const ext = loadExtensionWithMockVscode(vscodeApi);

  // Safe .NET env
  const env = ext.buildSafeDotnetEnv({ PATH: '/usr/bin' });
  assert.equal(env.DOTNET_ADD_GLOBAL_TOOLS_TO_PATH, '0');
  assert.equal(env.DOTNET_NOLOGO, '1');
  assert.equal(env.DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE, 'true');
  assert.equal(env.DOTNET_SKIP_WORKLOAD_INTEGRITY_CHECK, '1');
  assert.equal(env.DOTNET_GENERATE_ASPNET_CERTIFICATE, '0');

  // Auto-check filter
  assert.equal(ext.shouldAutoCheckFile('/proj/Scripts/HeroActor.cs'), true);
  assert.equal(ext.shouldAutoCheckFile('/proj/Generated/UnrealEngine.g.cs'), false);
  assert.equal(ext.shouldAutoCheckFile('/proj/Source/MyGame/MyGame.Build.cs'), false);
  assert.equal(ext.shouldAutoCheckFile('/proj/Source/MyGameEditor.Target.cs'), false);
  assert.equal(ext.shouldAutoCheckFile('/proj/Plugins/AvidScript/Tools/AvidScript2.Compiler/Program.cs'), false);
  assert.equal(ext.shouldAutoCheckFile('/proj/Scripts/README.md'), false);

  // Compiler output parsing with noise around JSON
  const parsed = ext.parseCompilerOutput('noise line\n{"success":false,"total_ms":14.5,"diagnostics":[{"id":"AVID004","severity":"Error","message":"RPC must return void","file":"Hero.cs","line":10,"column":5}]}\n');
  assert.equal(parsed.success, false);
  assert.equal(parsed.total_ms, 14.5);
  assert.equal(parsed.diagnostics.length, 1);
  assert.equal(parsed.diagnostics[0].id, 'AVID004');

  // Diagnostic mapping (1-based -> 0-based)
  const targetScript = path.resolve(os.tmpdir(), 'workspace', 'Hero.cs');
  const diagMap = ext.buildVsCodeDiagnostics(
    [
      { id: 'AVID001', severity: 'Error', message: 'Bad base class', file: 'Hero.cs', line: 5, column: 12 },
      { id: 'CS0168', severity: 'Warning', message: 'Unused var', file: 'Hero.cs', line: 9, column: 3 },
      { id: 'AVID006', severity: 'Error', message: 'Unsupported type', file: 'AvidCoreLib.cs', line: 1, column: 1 },
    ],
    targetScript,
    false,
    path.dirname(targetScript),
    vscodeApi
  );
  const heroDiags = diagMap.get(targetScript);
  assert.ok(heroDiags && heroDiags.length === 3);
  assert.equal(heroDiags[0].code, 'AVID001');
  assert.equal(heroDiags[0].source, 'AvidScript');
  assert.equal(heroDiags[0].severity, vscodeApi.DiagnosticSeverity.Error);
  assert.equal(heroDiags[0].range.start.line, 4);
  assert.equal(heroDiags[0].range.start.character, 11);
  assert.equal(heroDiags[1].severity, vscodeApi.DiagnosticSeverity.Warning);

  // Bridge payload mapping matches AvidScriptMcpServer.cs & AvidScriptAiBridge.cpp
  assert.deepEqual(
    ext.buildBridgeToolPayload('avidscript_script_reload', { module_id: 'ModA', file_name: 'A.cs', source: 'class A {}' }),
    { tool: 'script_reload', module_id: 'ModA', file_name: 'A.cs', source: 'class A {}' }
  );
  assert.deepEqual(
    ext.buildBridgeToolPayload('avidscript_generate_stubs', { types: ['Actor', 'Pawn'] }),
    { tool: 'generate_stubs', types: ['Actor', 'Pawn'] }
  );
  assert.deepEqual(
    ext.buildBridgeToolPayload('avidscript_runtime_inspect', {}),
    { tool: 'runtime_inspect' }
  );
  assert.throws(() => ext.buildBridgeToolPayload('unknown_tool', {}), /Unsupported AvidScript UE Bridge tool/);
});

// 3. Activation, DAP descriptor factory & config provider, clean disposal
test('extension.js activation, DAP DebugAdapterExecutable (dotnet <dll> dap), and clean disposal', () => {
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'avidscript-dap-'));
  try {
    const pluginDir = path.join(tmpDir, 'Plugins', 'AvidScript');
    const compilerDir = path.join(pluginDir, 'Tools', 'AvidScript2.Compiler', 'bin', 'Release', 'net8.0');
    fs.mkdirSync(compilerDir, { recursive: true });
    fs.writeFileSync(path.join(pluginDir, 'global.json'), '{"sdk":{"version":"8.0.416"}}', 'utf8');
    const fakeDll = path.join(compilerDir, 'AvidScript2.Compiler.dll');
    fs.writeFileSync(fakeDll, 'stub', 'utf8');
    const scriptPath = path.join(tmpDir, 'HeroActor.cs');
    fs.writeFileSync(scriptPath, 'public class Hero {}', 'utf8');

    const { vscodeApi, state } = createMockVscode({
      workspaceFolders: [{ uri: { fsPath: tmpDir } }],
      config: { statusPollIntervalMs: 0, dotnetPath: 'dotnet' },
      activeTextEditor: {
        document: {
          languageId: 'csharp',
          fileName: scriptPath,
          isUntitled: false,
          isDirty: false,
          uri: { fsPath: scriptPath },
          getText: () => 'public class Hero {}',
        },
      },
    });
    const ext = loadExtensionWithMockVscode(vscodeApi);
    const context = { extensionPath: EXT_DIR, subscriptions: [] };
    ext.activate(context);

    // Check all 5 commands & DAP registrations
    for (const cmd of [
      'avidscript.checkOffline',
      'avidscript.hotReloadUe',
      'avidscript.generateStubs',
      'avidscript.inspectRuntime',
      'avidscript.writeMcpConfig',
    ]) {
      assert.ok(state.commands.has(cmd), `Expected command ${cmd} to be registered`);
    }
    assert.ok(state.dapFactories.has('avidscript'), 'DAP factory must be registered');
    assert.ok(state.dapProviders.has('avidscript'), 'DAP config provider must be registered');
    assert.equal(state.statusBarItems.length, 1);
    assert.equal(state.statusBarItems[0].visible, true);

    // Verify DebugConfigurationProvider resolves empty F5 launch config
    const provider = state.dapProviders.get('avidscript');
    const resolved = provider.resolveDebugConfiguration(null, {});
    assert.equal(resolved.type, 'avidscript');
    assert.equal(resolved.request, 'launch');
    assert.equal(resolved.file, scriptPath);
    assert.equal(resolved.export, 'main');

    // Verify DebugAdapterDescriptorFactory spawns dotnet <compilerDll> dap with plugin cwd & safe env
    const factory = state.dapFactories.get('avidscript');
    const desc = factory.createDebugAdapterDescriptor({ configuration: resolved });
    assert.ok(desc instanceof vscodeApi.DebugAdapterExecutable);
    assert.equal(desc.command, 'dotnet');
    assert.deepEqual(desc.args, [fakeDll, 'dap']);
    assert.equal(path.resolve(desc.options.cwd), path.resolve(pluginDir));
    assert.equal(desc.options.env.DOTNET_NOLOGO, '1');
    assert.equal(desc.options.env.DOTNET_ADD_GLOBAL_TOOLS_TO_PATH, '0');

    // Clean disposal
    for (const sub of context.subscriptions) {
      if (sub && typeof sub.dispose === 'function') {
        sub.dispose();
      }
    }
    ext.deactivate();
    assert.equal(state.commands.size, 0);
    assert.equal(state.dapFactories.size, 0);
    assert.equal(state.statusBarItems[0].disposed, true);
    assert.equal(state.diagnosticCollections[0].disposed, true);
  } finally {
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});

// 4. End-to-end offline check & save auto-check with real child process mock compiler
test('avidscript.checkOffline and autoCheckOnSave publish CS*/AVID001-006 squiggles and clear on fix', async () => {
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'avidscript-check-'));
  try {
    const mockCompilerJs = path.join(tmpDir, 'mock-compiler.js');
    fs.writeFileSync(
      mockCompilerJs,
      [
        'const fs = require("fs");',
        'const cmd = process.argv[2];',
        'const target = process.argv[3];',
        'if (cmd !== "check") process.exit(2);',
        'const src = fs.readFileSync(target, "utf8");',
        'if (src.includes("BROKEN")) {',
        '  console.log(JSON.stringify({',
        '    success: false, total_ms: 9.4, wasm_size_bytes: 0, dynamic_ue_classes: [],',
        '    diagnostics: [',
        '      { id: "AVID001", severity: "Error", message: "[UClass] must inherit from AvidActor", file: require("path").basename(target), line: 3, column: 7 },',
        '      { id: "CS0103", severity: "Error", message: "The name Foo does not exist", file: require("path").basename(target), line: 6, column: 11 }',
        '    ]',
        '  }));',
        '  process.exit(1);',
        '} else {',
        '  console.log(JSON.stringify({',
        '    success: true, total_ms: 11.2, wasm_size_bytes: 4096, dynamic_ue_classes: [{ name: "AHero" }], diagnostics: []',
        '  }));',
        '  process.exit(0);',
        '}',
      ].join('\n'),
      'utf8'
    );

    const scriptPath = path.join(tmpDir, 'HeroActor.cs');
    fs.writeFileSync(scriptPath, '// BROKEN\nclass Bad {}', 'utf8');
    const buildCsPath = path.join(tmpDir, 'MyModule.Build.cs');
    fs.writeFileSync(buildCsPath, '// BROKEN\nclass BuildRules {}', 'utf8');

    const { vscodeApi, state } = createMockVscode({
      workspaceFolders: [{ uri: { fsPath: tmpDir } }],
      config: {
        dotnetPath: process.execPath,
        compilerDllPath: mockCompilerJs,
        autoCheckOnSave: true,
        statusPollIntervalMs: 0,
      },
      activeTextEditor: {
        document: {
          languageId: 'csharp',
          fileName: scriptPath,
          isUntitled: false,
          isDirty: false,
          uri: { fsPath: scriptPath },
          getText: () => fs.readFileSync(scriptPath, 'utf8'),
        },
      },
    });
    const ext = loadExtensionWithMockVscode(vscodeApi);
    const context = { extensionPath: EXT_DIR, subscriptions: [] };
    ext.activate(context);

    // Run checkOffline on broken script
    const res1 = await vscodeApi.commands.executeCommand('avidscript.checkOffline');
    assert.equal(res1.success, false);
    const col = state.diagnosticCollections[0];
    const diags1 = col.get(vscodeApi.Uri.file(scriptPath));
    assert.ok(diags1 && diags1.length === 2, 'Expected 2 diagnostics published');
    assert.equal(diags1[0].code, 'AVID001');
    assert.equal(diags1[0].range.start.line, 2);
    assert.equal(diags1[0].range.start.character, 6);
    assert.equal(diags1[1].code, 'CS0103');
    assert.ok(state.warnMessages.some((m) => m.msg.includes('AVID001') && m.msg.includes('CS0103')));

    // Verify Build.cs is ignored by onDidSaveTextDocument auto-check
    state.saveListeners[0]({ uri: vscodeApi.Uri.file(buildCsPath), isUntitled: false });
    await new Promise((r) => setTimeout(r, 150));
    assert.equal(col.get(vscodeApi.Uri.file(buildCsPath)), undefined, '*.Build.cs should be skipped on autoCheckOnSave');

    // Fix file and re-check -> squiggles cleared
    fs.writeFileSync(scriptPath, 'class Good : AvidActor {}', 'utf8');
    const res2 = await vscodeApi.commands.executeCommand('avidscript.checkOffline');
    assert.equal(res2.success, true);
    assert.equal(col.get(vscodeApi.Uri.file(scriptPath)), undefined, 'Squiggles must clear after clean check');
    assert.ok(state.infoMessages.some((m) => m.msg.includes('AvidScript Check OK') && m.msg.includes('4.0 KB WasmGC')));

    ext.deactivate();
  } finally {
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});

// 5. Real Loopback HTTP Bridge tests: /avidscript/health + /avidscript/tool (hotReloadUe, generateStubs, inspectRuntime)
test('Live Loopback HTTP Bridge: health status bar, hotReloadUe, generateStubs, and inspectRuntime', async () => {
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'avidscript-bridge-'));
  const receivedRequests = [];
  let failReload = false;

  const server = http.createServer((req, res) => {
    const chunks = [];
    req.on('data', (c) => chunks.push(c));
    req.on('end', () => {
      const raw = Buffer.concat(chunks).toString('utf8');
      if (req.method === 'GET' && req.url === '/avidscript/health') {
        receivedRequests.push({ method: 'GET', url: req.url });
        res.writeHead(200, { 'Content-Type': 'application/json' });
        res.end(JSON.stringify({ ok: true, service: 'avidscript2-editor-bridge', version: '2.0' }));
        return;
      }
      if (req.method === 'POST' && req.url === '/avidscript/tool') {
        const body = JSON.parse(raw);
        receivedRequests.push({ method: 'POST', url: req.url, body });
        res.writeHead(200, { 'Content-Type': 'application/json' });
        if (body.tool === 'script_reload') {
          if (failReload) {
            res.end(JSON.stringify({
              ok: false,
              error: 'AVID003 callback missing',
              diagnostics: [{ id: 'AVID003', severity: 'Error', message: 'Missing OnRep_HP', file: body.file_name, line: 4, column: 9 }],
            }));
          } else {
            res.end(JSON.stringify({
              ok: true,
              module_id: body.module_id,
              compile_ok: true,
              structural_change: true,
              compile_roundtrip_ms: 13.7,
              compiler_total_ms: 8.9,
              reload_ms: 2.4,
              wasm_size_bytes: 5120,
              registered_classes: ['AAvidHeroSampleActor'],
              diagnostics: [],
            }));
          }
          return;
        }
        if (body.tool === 'generate_stubs') {
          res.end(JSON.stringify({
            ok: true,
            source_length: 68,
            csharp_source: '// Auto-generated UE 5.8 Stubs\nnamespace AvidScript.Unreal { class AActor {} }\n',
          }));
          return;
        }
        if (body.tool === 'runtime_inspect') {
          res.end(JSON.stringify({
            ok: true,
            initialized: true,
            live_object_handles: 7,
            last_runtime_error: '',
            modules: [
              {
                module_id: 'DefaultWorkspace',
                classes: [
                  { name: 'AAvidHeroSampleActor', structural_generation: 2, property_count: 3, function_count: 2 },
                ],
              },
            ],
          }));
          return;
        }
      }
      res.writeHead(404, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({ ok: false, error: 'not_found' }));
    });
  });

  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
  const port = server.address().port;
  const bridgeUrl = `http://127.0.0.1:${port}`;

  try {
    const scriptPath = path.join(tmpDir, 'HeroActor.cs');
    const scriptContent = 'using AvidScript;\npublic class AAvidHeroSampleActor : AvidActor {}\n';
    fs.writeFileSync(scriptPath, scriptContent, 'utf8');

    const { vscodeApi, state } = createMockVscode({
      workspaceFolders: [{ uri: { fsPath: tmpDir } }],
      config: { ueBridgeUrl: bridgeUrl, statusPollIntervalMs: 0 },
      activeTextEditor: {
        document: {
          languageId: 'csharp',
          fileName: scriptPath,
          isUntitled: false,
          isDirty: false,
          uri: { fsPath: scriptPath },
          getText: () => scriptContent,
        },
      },
    });
    const ext = loadExtensionWithMockVscode(vscodeApi);
    const context = { extensionPath: EXT_DIR, subscriptions: [] };
    const api = ext.activate(context);

    // 1. Health check updates status bar to Connected
    const online = await api.refreshBridgeStatus();
    assert.equal(online, true);
    assert.ok(state.statusBarItems[0].text.includes('Connected'));

    // 2. hotReloadUe success
    const reloadResp = await vscodeApi.commands.executeCommand('avidscript.hotReloadUe');
    assert.equal(reloadResp.ok, true);
    const reloadReq = receivedRequests.find((r) => r.body && r.body.tool === 'script_reload');
    assert.ok(reloadReq, 'Expected POST /avidscript/tool with tool=script_reload');
    assert.equal(reloadReq.body.module_id, 'DefaultWorkspace');
    assert.equal(reloadReq.body.file_name, 'HeroActor.cs');
    assert.equal(reloadReq.body.source, scriptContent);
    assert.ok(
      state.infoMessages.some((m) => m.msg.includes('13.7 ms') && m.msg.includes('2.4 ms') && m.msg.includes('structural UClass change')),
      'Hot reload toast must show compile/reload ms and structural change'
    );

    // 2b. hotReloadUe failure publishes diagnostics squiggles
    failReload = true;
    const failedResp = await vscodeApi.commands.executeCommand('avidscript.hotReloadUe');
    assert.equal(failedResp.ok, false);
    const reloadDiags = state.diagnosticCollections[0].get(vscodeApi.Uri.file(scriptPath));
    assert.ok(reloadDiags && reloadDiags.length === 1 && reloadDiags[0].code === 'AVID003');
    failReload = false;

    // 3. generateStubs writes Generated/UnrealEngine.g.cs
    state.inputBoxResponse = 'Actor, Pawn, Character';
    const stubResp = await vscodeApi.commands.executeCommand('avidscript.generateStubs');
    assert.equal(stubResp.ok, true);
    const stubReq = receivedRequests.find((r) => r.body && r.body.tool === 'generate_stubs');
    assert.deepEqual(stubReq.body.types, ['Actor', 'Pawn', 'Character']);
    const writtenStubPath = path.join(tmpDir, 'Generated', 'UnrealEngine.g.cs');
    assert.ok(fs.existsSync(writtenStubPath), 'Generated/UnrealEngine.g.cs must be written');
    assert.ok(fs.readFileSync(writtenStubPath, 'utf8').includes('class AActor'));

    // 4. inspectRuntime reports modules, UClasses, and live handles
    const inspectResp = await vscodeApi.commands.executeCommand('avidscript.inspectRuntime');
    assert.equal(inspectResp.ok, true);
    assert.equal(state.outputShown, true);
    assert.ok(state.outputLines.some((l) => l.includes('AAvidHeroSampleActor') && l.includes('gen=2')));
    assert.ok(state.infoMessages.some((m) => m.msg.includes('1 module(s)') && m.msg.includes('1 UClass(es)') && m.msg.includes('7 live handle(s)')));

    // 5. Stop server -> health check transitions status bar to Offline cleanly
    await new Promise((resolve) => server.close(resolve));
    const offline = await api.refreshBridgeStatus();
    assert.equal(offline, false);
    assert.ok(state.statusBarItems[0].text.includes('Offline'));

    ext.deactivate();
  } finally {
    if (server.listening) {
      await new Promise((resolve) => server.close(resolve));
    }
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});

// 6. writeMcpConfig command generates clean portable .vscode/mcp.json and preserves sibling servers
test('avidscript.writeMcpConfig writes portable .vscode/mcp.json and preserves existing servers', async () => {
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'avidscript-mcp-'));
  try {
    const vscodeDir = path.join(tmpDir, '.vscode');
    fs.mkdirSync(vscodeDir, { recursive: true });
    const existingMcpPath = path.join(vscodeDir, 'mcp.json');
    fs.writeFileSync(
      existingMcpPath,
      JSON.stringify({ servers: { sibling: { type: 'stdio', command: 'echo' } } }, null, 2),
      'utf8'
    );

    const { vscodeApi } = createMockVscode({
      workspaceFolders: [{ uri: { fsPath: tmpDir } }],
      config: { ueBridgeUrl: 'http://127.0.0.1:19847', statusPollIntervalMs: 0 },
    });
    const ext = loadExtensionWithMockVscode(vscodeApi);
    const context = { extensionPath: EXT_DIR, subscriptions: [] };
    ext.activate(context);

    const res = await vscodeApi.commands.executeCommand('avidscript.writeMcpConfig');
    assert.equal(res.path, existingMcpPath);
    const raw = fs.readFileSync(existingMcpPath, 'utf8');
    const parsed = JSON.parse(raw);

    assert.deepEqual(parsed.servers.sibling, { type: 'stdio', command: 'echo' }, 'Existing MCP server entry must be preserved');
    assert.equal(parsed.servers.avidscript.type, 'stdio');
    assert.equal(parsed.servers.avidscript.command, 'dotnet');
    assert.deepEqual(parsed.servers.avidscript.args, [
      '${workspaceFolder}/Plugins/AvidScript/Tools/AvidScript2.Compiler/bin/Release/net8.0/AvidScript2.Compiler.dll',
      'mcp',
      '--ue-url',
      'http://127.0.0.1:19847',
    ]);
    assert.equal(parsed.servers.avidscript.env.DOTNET_NOLOGO, '1');
    assert.ok(!/[A-Z]:[\\/]+Users[\\/]+(?!<)[A-Za-z0-9._-]+[\\/]+/i.test(raw), 'mcp.json must not contain machine-specific user paths');

    ext.deactivate();
  } finally {
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});

// 7. OPC .vsix archive & manifest integrity
test('dist/avidscript-ue-2.2.0.vsix OPC ZIP archive & manifest integrity', () => {
  assert.ok(fs.existsSync(VSIX_PATH), `Expected packaged VSIX at ${VSIX_PATH}`);
  const vsixBuf = fs.readFileSync(VSIX_PATH);
  const entries = readZipArchive(vsixBuf);

  const expectedEntries = [
    '[Content_Types].xml',
    'extension.vsixmanifest',
    'extension/README.md',
    'extension/extension.js',
    'extension/media/icon.png',
    'extension/package.json',
  ];
  assert.deepEqual(Array.from(entries.keys()).sort(), expectedEntries, 'VSIX entry set must match exact runtime whitelist');

  for (const name of entries.keys()) {
    assert.ok(!name.includes('\\'), `VSIX entry must use forward slashes: ${name}`);
  }

  // Validate [Content_Types].xml (ECMA-376: no leading dots on Extension)
  const contentTypesXml = entries.get('[Content_Types].xml').toString('utf8');
  assert.ok(contentTypesXml.includes('http://schemas.openxmlformats.org/package/2006/content-types'));
  assert.ok(contentTypesXml.includes('Extension="vsixmanifest"'));
  assert.ok(contentTypesXml.includes('Extension="json"'));
  assert.ok(contentTypesXml.includes('Extension="js"'));
  assert.ok(contentTypesXml.includes('Extension="md"'));
  assert.ok(contentTypesXml.includes('Extension="png"'));
  assert.ok(!/Extension="\./.test(contentTypesXml), 'OPC Content_Types Extension must not start with a dot');

  // Validate extension.vsixmanifest
  const manifestXml = entries.get('extension.vsixmanifest').toString('utf8');
  assert.ok(manifestXml.includes('Version="2.0.0"'));
  assert.ok(manifestXml.includes('Id="avidscript-ue"'));
  assert.ok(manifestXml.includes('Version="2.2.0"'));
  assert.ok(manifestXml.includes('Publisher="avidscript"'));
  assert.ok(manifestXml.includes('Id="Microsoft.VisualStudio.Code"'));
  assert.ok(manifestXml.includes('Id="Microsoft.VisualStudio.Code.Engine" Value="^1.85.0"'));

  // Every <Asset Path="..."> inside extension.vsixmanifest must resolve in the archive
  const assetMatches = Array.from(manifestXml.matchAll(/<Asset\b[^>]*Path="([^"]+)"/g));
  assert.ok(assetMatches.length >= 3, 'Expected at least 3 assets in extension.vsixmanifest');
  for (const m of assetMatches) {
    assert.ok(entries.has(m[1]), `Asset Path '${m[1]}' referenced in extension.vsixmanifest is missing from VSIX`);
  }

  // Verify extension payloads match source files
  assert.deepEqual(
    JSON.parse(entries.get('extension/package.json').toString('utf8')),
    JSON.parse(fs.readFileSync(PKG_PATH, 'utf8'))
  );
  assert.equal(
    entries.get('extension/extension.js').toString('utf8'),
    fs.readFileSync(EXT_JS_PATH, 'utf8')
  );

  // Verify PNG magic signature on icon
  const pngBytes = entries.get('extension/media/icon.png');
  assert.deepEqual(
    Array.from(pngBytes.subarray(0, 8)),
    [137, 80, 78, 71, 13, 10, 26, 10],
    'extension/media/icon.png must be a valid PNG'
  );
});

// 8. Privacy & Hygiene guard (exact Verify.ps1 regexes across all extension files + VSIX text payloads)
test('Privacy & hygiene scan: zero personal paths or secret markers in source files or VSIX', () => {
  const userPathRegex = /[A-Z]:[\\/]+Users[\\/]+(?!<)[A-Za-z0-9._-]+[\\/]+/i;
  const secretRegex = /(-----BEGIN [A-Z ]*PRIVATE KEY-----|ghp_[A-Za-z0-9]{20,}|sk-[A-Za-z0-9]{20,}|AKIA[0-9A-Z]{16})/i;

  const textFiles = [
    'package.json',
    'extension.js',
    'README.md',
    'package-vsix.ps1',
    'test-extension.mjs',
  ];
  for (const rel of textFiles) {
    const content = fs.readFileSync(path.join(EXT_DIR, rel), 'utf8');
    assert.ok(!userPathRegex.test(content), `Personal user path detected in ${rel}`);
    assert.ok(!secretRegex.test(content), `Secret marker detected in ${rel}`);
  }

  const entries = readZipArchive(fs.readFileSync(VSIX_PATH));
  for (const [name, buf] of entries.entries()) {
    if (name.endsWith('.png')) continue;
    const content = buf.toString('utf8');
    assert.ok(!userPathRegex.test(content), `Personal user path detected in VSIX entry ${name}`);
    assert.ok(!secretRegex.test(content), `Secret marker detected in VSIX entry ${name}`);
  }
});

// Execute all tests sequentially and report crisp summary
let passed = 0;
let failed = 0;
for (const t of tests) {
  const start = performance.now();
  try {
    await t.fn();
    passed += 1;
    console.log(`[PASS] ${t.name} (${(performance.now() - start).toFixed(1)} ms)`);
  } catch (err) {
    failed += 1;
    console.error(`[FAIL] ${t.name}: ${err && err.stack ? err.stack : err}`);
  }
}

console.log(`\nAvidScript VS Code Extension Tests: ${passed}/${tests.length} passed, ${failed} failed.`);
if (failed > 0) {
  process.exit(1);
}
