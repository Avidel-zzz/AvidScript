#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformTime.h"
#include "AvidScriptPuertsBenchBridge.generated.h"

/**
 * Neutral UE 5.8 UObject bridge shared by the same-process Head-to-Head Benchmark
 * comparing Native C++, AvidScript 2.1 (WasmGC + Direct Raw FFI + UeBatch), and Tencent Puerts V8.
 */
UCLASS()
class UAvidScriptPuertsBenchBridge : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadWrite, Category = "Benchmark")
	float Health = 0.0f;

	UPROPERTY(BlueprintReadWrite, Category = "Benchmark")
	TArray<TObjectPtr<AActor>> BenchActors;

	UFUNCTION(BlueprintCallable, Category = "Benchmark")
	double NowMs() const
	{
		return FPlatformTime::Seconds() * 1000.0;
	}

	UFUNCTION(BlueprintCallable, Category = "Benchmark")
	double GetActorLocX(AActor* Actor) const
	{
		return Actor ? Actor->GetActorLocation().X : 0.0;
	}

	UFUNCTION(BlueprintCallable, Category = "Benchmark")
	bool SetActorLocXYZ(AActor* Actor, double X, double Y, double Z) const
	{
		return Actor ? Actor->SetActorLocation(FVector(X, Y, Z), false, nullptr, ETeleportType::TeleportPhysics) : false;
	}

	UFUNCTION(BlueprintCallable, Category = "Benchmark")
	bool AddActorOffsetXYZ(AActor* Actor, double DX, double DY, double DZ) const
	{
		if (!Actor) return false;
		Actor->AddActorWorldOffset(FVector(DX, DY, DZ), false, nullptr, ETeleportType::TeleportPhysics);
		return true;
	}

	// Results populated directly by the Puerts V8 benchmark script
	UPROPERTY(BlueprintReadWrite, Category = "Benchmark")
	double PuertsComputeMs = 0.0;

	UPROPERTY(BlueprintReadWrite, Category = "Benchmark")
	int32 PuertsComputeResult = 0;

	UPROPERTY(BlueprintReadWrite, Category = "Benchmark")
	double PuertsPropPairNs = 0.0;

	UPROPERTY(BlueprintReadWrite, Category = "Benchmark")
	double PuertsStdLocPairNs = 0.0;

	UPROPERTY(BlueprintReadWrite, Category = "Benchmark")
	double PuertsScalarLocPairNs = 0.0;

	UPROPERTY(BlueprintReadWrite, Category = "Benchmark")
	double PuertsActors1000StdFrameMs = 0.0;

	UPROPERTY(BlueprintReadWrite, Category = "Benchmark")
	double PuertsActors1000ScalarFrameMs = 0.0;

	UPROPERTY(BlueprintReadWrite, Category = "Benchmark")
	bool bPuertsCompleted = false;

	UPROPERTY(BlueprintReadWrite, Category = "Benchmark")
	FString PuertsError;
};
