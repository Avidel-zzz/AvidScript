#include "Workspace/AvidScriptWorkspaceScaffolder.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Reflection/AvidScriptReflectionGenerator.h"

bool FAvidScriptWorkspaceScaffolder::CreateOrUpdateWorkspace(const FString& WorkspaceRoot, FString& OutError)
{
	OutError.Reset();
	const FString FullRoot = FPaths::ConvertRelativePathToFull(WorkspaceRoot);
	const FString GeneratedDir = FPaths::Combine(FullRoot, TEXT("Generated"));
	if (!IFileManager::Get().MakeDirectory(*GeneratedDir, true))
	{
		OutError = FString::Printf(TEXT("Failed to create workspace directory '%s'."), *GeneratedDir);
		return false;
	}

	// 1. Emit IDE-ready .csproj (uses generated AvidCoreLib.g.cs + UnrealEngine.g.cs so VS Code/Rider get full IntelliSense!)
	const FString CsprojPath = FPaths::Combine(FullRoot, TEXT("AvidScript.Gameplay.csproj"));
	const FString CsprojContent = TEXT(
R"XML(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net8.0</TargetFramework>
    <LangVersion>12.0</LangVersion>
    <ImplicitUsings>disable</ImplicitUsings>
    <Nullable>disable</Nullable>
    <NoStdLib>true</NoStdLib>
    <NoConfig>true</NoConfig>
    <DisableImplicitFrameworkReferences>true</DisableImplicitFrameworkReferences>
    <GenerateAssemblyInfo>false</GenerateAssemblyInfo>
    <GenerateTargetFrameworkAttribute>false</GenerateTargetFrameworkAttribute>
  </PropertyGroup>
</Project>
)XML");
	if (!FFileHelper::SaveStringToFile(CsprojContent, *CsprojPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		OutError = FString::Printf(TEXT("Failed to write '%s'."), *CsprojPath);
		return false;
	}

	// 2. Emit Generated/AvidCoreLib.g.cs via AvidScript2.Compiler emit-corelib
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("AvidScript"));
	if (!Plugin.IsValid())
	{
		OutError = TEXT("AvidScript plugin descriptor unavailable.");
		return false;
	}
	const FString PluginDir = FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir());
	const FString CompilerDll = FPaths::Combine(PluginDir, TEXT("Tools/AvidScript2.Compiler/bin/Release/net8.0/AvidScript2.Compiler.dll"));
	const FString CoreLibOutPath = FPaths::Combine(GeneratedDir, TEXT("AvidCoreLib.g.cs"));
	if (FPaths::FileExists(CompilerDll))
	{
		const FString UserProfile = FPlatformMisc::GetEnvironmentVariable(TEXT("USERPROFILE"));
		FString DotnetExe = FPaths::Combine(UserProfile, TEXT(".dotnet/dotnet.exe"));
		if (!FPaths::FileExists(DotnetExe)) DotnetExe = TEXT("dotnet");

		FPlatformMisc::SetEnvironmentVar(TEXT("DOTNET_ADD_GLOBAL_TOOLS_TO_PATH"), TEXT("0"));
		FPlatformMisc::SetEnvironmentVar(TEXT("DOTNET_NOLOGO"), TEXT("1"));
		FPlatformMisc::SetEnvironmentVar(TEXT("DOTNET_SKIP_WORKLOAD_INTEGRITY_CHECK"), TEXT("1"));
		FPlatformMisc::SetEnvironmentVar(TEXT("DOTNET_GENERATE_ASPNET_CERTIFICATE"), TEXT("0"));

		int32 ExitCode = -1;
		FString StdOut, StdErr;
		const FString Args = FString::Printf(TEXT("\"%s\" emit-corelib \"%s\""), *CompilerDll, *CoreLibOutPath);
		FPlatformProcess::ExecProcess(*DotnetExe, *Args, &ExitCode, &StdOut, &StdErr, *PluginDir);
		if (ExitCode != 0 || !FPaths::FileExists(CoreLibOutPath))
		{
			OutError = FString::Printf(TEXT("emit-corelib failed (exit=%d): %s %s"), ExitCode, *StdOut, *StdErr);
			return false;
		}
	}

	// 3. Generate full automatic UE 5.8 OOP reflection stubs (Actor, SceneComponent, Pawn, Character)
	FString StubsCs;
	const TArray<FString> CoreUeTypes = { TEXT("Actor"), TEXT("SceneComponent"), TEXT("Pawn"), TEXT("Character") };
	if (!FAvidScriptReflectionGenerator::GenerateCSharpStubsForClasses(CoreUeTypes, StubsCs, OutError))
	{
		return false;
	}
	const FString StubsPath = FPaths::Combine(GeneratedDir, TEXT("UnrealEngine.g.cs"));
	if (!FFileHelper::SaveStringToFile(StubsCs, *StubsPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		OutError = FString::Printf(TEXT("Failed to write '%s'."), *StubsPath);
		return false;
	}

	// 4. Write starter HeroActor.cs ONLY if absent (never overwrite user gameplay code)
	const FString StarterPath = FPaths::Combine(FullRoot, TEXT("HeroActor.cs"));
	if (!FPaths::FileExists(StarterPath))
	{
		const FString StarterCs = TEXT(R"CS(using AvidScript;
using AvidScript.Unreal;
using System.Threading.Tasks;

namespace GameScripts
{
    [UClass(Blueprintable = true, BlueprintType = true)]
    public class AAvidHeroSampleActor : AvidActor
    {
        [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat")]
        public float MoveSpeed { get; set; }

        [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat")]
        public int PulseCount { get; set; }

        public override void BeginPlay()
        {
            StartPulseAsync();
        }

        private async void StartPulseAsync()
        {
            try
            {
                await AvidScheduler.DelaySeconds(0.5f, DestroyCancellationToken);
                PulseCount = PulseCount + 1;
                Log("AvidScript 2.0 async coroutine pulsed!");
            }
            catch (System.OperationCanceledException)
            {
                // Actor destroyed cleanly; coroutine cancelled automatically.
            }
        }

        public override void Tick(float deltaSeconds)
        {
            if (MoveSpeed != 0.0f)
            {
                FVector loc = GetActorLocation();
                SetActorLocation(new FVector(loc.X, loc.Y, loc.Z + MoveSpeed * deltaSeconds));
            }
        }
    }
}
)CS");
		if (!FFileHelper::SaveStringToFile(StarterCs, *StarterPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			OutError = FString::Printf(TEXT("Failed to write starter script '%s'."), *StarterPath);
			return false;
		}
	}

	return true;
}
