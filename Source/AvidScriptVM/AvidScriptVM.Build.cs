using System;
using System.IO;
using System.Security.Cryptography;
using UnrealBuildTool;

public class AvidScriptVM : ModuleRules
{
	public AvidScriptVM(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new[]
			{
				"AvidScriptCore",
				"Core"
			}
		);

		PrivateDependencyModuleNames.Add("Projects");

		if (Target.Platform == UnrealTargetPlatform.Android)
		{
			string AndroidWasmtimeBase = Path.Combine(
				ModuleDirectory,
				"..",
				"ThirdParty",
				"Wasmtime",
				"installed",
				"Android",
				"arm64");
			string AndroidPerfRoot = Path.Combine(AndroidWasmtimeBase, "v45.0.0-avidscript.3");
			string AndroidPerfInclude = Path.Combine(AndroidPerfRoot, "include");
			string AndroidPerfHeader = Path.Combine(AndroidPerfInclude, "wasmtime.h");
			string AndroidPerfStaticLib = Path.Combine(AndroidPerfRoot, "lib", "libwasmtime.a");
			string AndroidPerfLicense = Path.Combine(AndroidPerfRoot, "LICENSE");
			string AndroidPerfMarker = Path.Combine(AndroidPerfRoot, ".avidscript-wasmtime-performance-managed.json");

			bool bHasAndroidPerfLayout =
				Target.Architecture == UnrealArch.Arm64 &&
				Directory.Exists(AndroidPerfInclude) &&
				File.Exists(AndroidPerfHeader) &&
				File.Exists(AndroidPerfStaticLib);

			if (bHasAndroidPerfLayout)
			{
				// Prefer v45.0.0-avidscript.3 static library matching Win64 AOT precompiler ABI & tunables.
				PrivateDefinitions.Add("AVIDSCRIPT_WITH_WASMTIME=1");
				PrivateDefinitions.Add("AVIDSCRIPT_WITH_WASMTIME_PERFORMANCE_TOOLCHAIN=1");
				PrivateDefinitions.Add("AVIDSCRIPT_WASMTIME_DLL_SHA256=\"unavailable\"");
				PrivateDefinitions.Add($"AVIDSCRIPT_WASMTIME_ANDROID_STATIC_SHA256=\"{ComputeFileSha256(AndroidPerfStaticLib)}\"");

				PrivateIncludePaths.Add(AndroidPerfInclude);
				PublicAdditionalLibraries.Add(AndroidPerfStaticLib);
				PublicSystemLibraries.AddRange(new[] { "dl", "m", "log" });
				ExternalDependencies.Add(AndroidPerfStaticLib);
				if (File.Exists(AndroidPerfMarker))
				{
					ExternalDependencies.Add(AndroidPerfMarker);
				}
				if (File.Exists(AndroidPerfLicense))
				{
					RuntimeDependencies.Add(
						"$(PluginDir)/Binaries/Android/wasmtime.LICENSE.txt",
						AndroidPerfLicense,
						StagedFileType.NonUFS);
				}
			}
			else
			{
				string AndroidOfficialRoot = Path.Combine(AndroidWasmtimeBase, "v45.0.0");
				string AndroidOfficialLib = Path.Combine(AndroidOfficialRoot, "lib", "libwasmtime.a");
				string AndroidOfficialHeader = Path.Combine(AndroidOfficialRoot, "include", "wasmtime.h");
				string AndroidOfficialLicense = Path.Combine(AndroidOfficialRoot, "LICENSE");
				string AndroidOfficialMarker = Path.Combine(AndroidOfficialRoot, ".avidscript-wasmtime-managed.json");
				if (Target.Architecture == UnrealArch.Arm64 &&
					File.Exists(AndroidOfficialLib) &&
					File.Exists(AndroidOfficialHeader) &&
					File.Exists(AndroidOfficialLicense) &&
					File.Exists(AndroidOfficialMarker))
				{
					PrivateDependencyModuleNames.Add("Wasmtime");
					PublicSystemLibraries.AddRange(new[] { "dl", "m", "log" });
				}
				else
				{
					PrivateDefinitions.Add("AVIDSCRIPT_WITH_WASMTIME=0");
					PrivateDefinitions.Add("AVIDSCRIPT_WITH_WASMTIME_PERFORMANCE_TOOLCHAIN=0");
				}
			}
		}
		else
		{
			PrivateDependencyModuleNames.Add("Wasmtime");
		}
	}

	private static string ComputeFileSha256(string FilePath)
	{
		using (SHA256 Hasher = SHA256.Create())
		using (FileStream Stream = File.OpenRead(FilePath))
		{
			return BitConverter.ToString(Hasher.ComputeHash(Stream))
				.Replace("-", string.Empty)
				.ToLowerInvariant();
		}
	}
}
