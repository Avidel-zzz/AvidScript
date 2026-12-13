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
				"Json",
				"Kismet",
				"Projects",
				"Slate",
				"SlateCore",
				"UnrealEd"
			}
		);
	}
}
