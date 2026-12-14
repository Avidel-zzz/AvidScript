using System.IO;
using UnrealBuildTool;

public class AvidScriptEditor : ModuleRules
{
	public AvidScriptEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new[]
			{
				"Core",
				"CoreUObject",
				"Engine",
				"AvidScriptCore",
				"AvidScriptRuntime"
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new[]
			{
				"AvidScriptVM",
				"BlueprintGraph",
				"DirectoryWatcher",
				"HTTPServer",
				"Json",
				"Kismet",
				"Projects",
				"Slate",
				"SlateCore",
				"Sockets",
				"ToolMenus",
				"UnrealEd"
			}
		);

		// Optional compile-time head-to-head benchmark harness against Tencent Puerts V8 when installed in host project.
		// Keeps AvidScript.uplugin, Core, VM, and Runtime 100% standalone with zero Puerts dependency.
		string PuertsJsEnvBuildCs = Path.Combine(PluginDirectory, "..", "Puerts", "Source", "JsEnv", "JsEnv.Build.cs");
		if (File.Exists(PuertsJsEnvBuildCs))
		{
			PrivateDependencyModuleNames.Add("JsEnv");
			PrivateDefinitions.Add("AVIDSCRIPT_WITH_PUERTS_BENCH=1");
		}
		else
		{
			PrivateDefinitions.Add("AVIDSCRIPT_WITH_PUERTS_BENCH=0");
		}
	}
}
