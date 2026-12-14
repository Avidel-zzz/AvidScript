#include "Runtime/AvidScriptPackageLoader.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Runtime/AvidScriptRuntimeHost.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

DEFINE_LOG_CATEGORY_STATIC(LogAvidScriptPackageLoader, Log, All);

EAvidScriptAotTarget FAvidScriptPackageLoader::GetCurrentPlatformDefaultTarget()
{
#if PLATFORM_ANDROID
	return EAvidScriptAotTarget::AndroidArm64;
#elif PLATFORM_IOS
	return EAvidScriptAotTarget::IosArm64;
#else
	return EAvidScriptAotTarget::Win64Baseline;
#endif
}

bool FAvidScriptPackageLoader::LoadPackagedModulesFromDirectory(
	const FString& PackagedRootDir,
	const EAvidScriptAotTarget HostTarget,
	int32& OutLoadedCount,
	FString& OutError)
{
	OutLoadedCount = 0;
	OutError.Reset();

	if (!FPaths::DirectoryExists(PackagedRootDir))
	{
		return true; // Nothing packaged yet -> clean no-op
	}

	TArray<FString> ManifestPaths;
	IFileManager::Get().FindFilesRecursive(ManifestPaths, *PackagedRootDir, TEXT("manifest.json"), true, false);
	ManifestPaths.Sort();

	const FString CpuProfile = FAvidScriptAotPrecompiler::GetCpuProfile(HostTarget);
	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();

	for (const FString& ManifestPath : ManifestPaths)
	{
		FString JsonText;
		if (!FFileHelper::LoadFileToString(JsonText, *ManifestPath))
		{
			OutError = FString::Printf(TEXT("Failed to read packaged manifest '%s'."), *ManifestPath);
			return false;
		}

		TSharedPtr<FJsonObject> Root;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
		if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
		{
			OutError = FString::Printf(TEXT("Invalid JSON in packaged manifest '%s'."), *ManifestPath);
			return false;
		}

		FString ModuleId;
		if (!Root->TryGetStringField(TEXT("module_id"), ModuleId) || ModuleId.IsEmpty())
		{
			ModuleId = FPaths::GetCleanFilename(FPaths::GetPath(ManifestPath));
		}

		FString DynamicTypesJson;
		Root->TryGetStringField(TEXT("dynamic_types_json"), DynamicTypesJson);

		const TSharedPtr<FJsonObject>* TargetsObj = nullptr;
		if (!Root->TryGetObjectField(TEXT("targets"), TargetsObj) || TargetsObj == nullptr || !TargetsObj->IsValid())
		{
			OutError = FString::Printf(TEXT("Manifest '%s' missing 'targets' map."), *ManifestPath);
			return false;
		}

		FString RelativeCwasm;
		if (!(*TargetsObj)->TryGetStringField(CpuProfile, RelativeCwasm) || RelativeCwasm.IsEmpty())
		{
			OutError = FString::Printf(
				TEXT("Manifest '%s' does not include an AOT artifact for profile '%s'."),
				*ManifestPath,
				*CpuProfile);
			return false;
		}

		const FString FullCwasmPath = FPaths::Combine(FPaths::GetPath(ManifestPath), RelativeCwasm);
		TArray<uint8> CwasmBytes;
		if (!FFileHelper::LoadFileToArray(CwasmBytes, *FullCwasmPath))
		{
			OutError = FString::Printf(TEXT("Failed to load packaged AOT binary '%s'."), *FullCwasmPath);
			return false;
		}

		FAvidScriptModuleReloadResult ReloadRes;
		if (!Host.LoadPrecompiledModule(ModuleId, CwasmBytes, DynamicTypesJson, HostTarget, ReloadRes, OutError))
		{
			return false;
		}

		++OutLoadedCount;
		UE_LOG(
			LogAvidScriptPackageLoader,
			Log,
			TEXT("Loaded zero-JIT packaged AvidScript module '%s' (%s, %d bytes) in %.2fms."),
			*ModuleId,
			*CpuProfile,
			CwasmBytes.Num(),
			ReloadRes.LoadAndInstantiateMs);
	}

	return true;
}
