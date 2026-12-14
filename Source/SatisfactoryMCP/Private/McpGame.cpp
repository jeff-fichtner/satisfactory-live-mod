#include "McpGame.h"

#include "Async/Async.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/PlatformProcess.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#include <atomic>

namespace McpGame
{
	UWorld* GetGameWorld()
	{
		if (!GEngine)
		{
			return nullptr;
		}
		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			if ((Ctx.WorldType == EWorldType::Game || Ctx.WorldType == EWorldType::PIE) && Ctx.World())
			{
				return Ctx.World();
			}
		}
		return nullptr;
	}

	bool RunOnGameThread(TFunction<void()> Fn, float TimeoutSec)
	{
		const TSharedRef<std::atomic<bool>, ESPMode::ThreadSafe> Done = MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(false);
		AsyncTask(ENamedThreads::GameThread, [Fn = MoveTemp(Fn), Done]()
		{
			Fn();
			Done->store(true);
		});
		const double Start = FPlatformTime::Seconds();
		while (!Done->load() && FPlatformTime::Seconds() - Start < TimeoutSec)
		{
			FPlatformProcess::Sleep(0.002f);
		}
		return Done->load();
	}

	FMcpToolResult Ok(const TSharedRef<FJsonObject>& Obj)
	{
		FString Text;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		FJsonSerializer::Serialize(Obj, Writer);
		FMcpToolResult Result;
		Result.bIsError = false;
		Result.Text = Text;
		return Result;
	}

	FMcpToolResult Error(const FString& Message)
	{
		const TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetStringField(TEXT("error"), Message);
		FMcpToolResult Result = Ok(Obj);
		Result.bIsError = true;
		return Result;
	}

	bool ReadNumber(const TSharedPtr<FJsonObject>& Args, const TCHAR* Field, double& Out)
	{
		return Args.IsValid() && Args->TryGetNumberField(Field, Out);
	}

	bool ReadPoint(const TSharedPtr<FJsonObject>& Args, const FString& Prefix, FVector& OutCm)
	{
		double X = 0, Y = 0, Z = 0;
		if (!ReadNumber(Args, *(Prefix + TEXT("x")), X) || !ReadNumber(Args, *(Prefix + TEXT("y")), Y) || !ReadNumber(Args, *(Prefix + TEXT("z")), Z))
		{
			return false;
		}
		OutCm = FVector(ToCm(X), ToCm(Y), ToCm(Z));
		return true;
	}

	TSharedRef<FJsonObject> PointToJson(const FVector& Cm)
	{
		const TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetNumberField(TEXT("x"), ToMeters(Cm.X));
		Obj->SetNumberField(TEXT("y"), ToMeters(Cm.Y));
		Obj->SetNumberField(TEXT("z"), ToMeters(Cm.Z));
		return Obj;
	}

	TSharedRef<FJsonObject> ColorToJson(const FLinearColor& Color)
	{
		const TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> Rgba;
		Rgba.Add(MakeShared<FJsonValueNumber>(Color.R));
		Rgba.Add(MakeShared<FJsonValueNumber>(Color.G));
		Rgba.Add(MakeShared<FJsonValueNumber>(Color.B));
		Rgba.Add(MakeShared<FJsonValueNumber>(Color.A));
		Obj->SetArrayField(TEXT("rgba"), Rgba);
		Obj->SetStringField(TEXT("hex"), Color.ToFColorSRGB().ToHex());
		return Obj;
	}

	bool ColorFromJson(const TSharedPtr<FJsonValue>& Value, FLinearColor& Out, FString& OutError)
	{
		if (!Value.IsValid())
		{
			OutError = TEXT("colour missing");
			return false;
		}
		if (Value->Type == EJson::String)
		{
			FString Hex = Value->AsString();
			Hex.RemoveFromStart(TEXT("#"));
			if (Hex.Len() != 6 && Hex.Len() != 8)
			{
				OutError = FString::Printf(TEXT("colour \"%s\" is not #RRGGBB or #RRGGBBAA"), *Value->AsString());
				return false;
			}
			Out = FLinearColor::FromSRGBColor(FColor::FromHex(Hex));
			return true;
		}
		if (Value->Type == EJson::Array)
		{
			const TArray<TSharedPtr<FJsonValue>>& Parts = Value->AsArray();
			if (Parts.Num() != 3 && Parts.Num() != 4)
			{
				OutError = TEXT("colour array must be [r,g,b] or [r,g,b,a]");
				return false;
			}
			double Channels[4] = {0, 0, 0, 1};
			for (int32 I = 0; I < Parts.Num(); ++I)
			{
				if (!Parts[I].IsValid() || Parts[I]->Type != EJson::Number)
				{
					OutError = TEXT("colour array values must be numbers");
					return false;
				}
				Channels[I] = Parts[I]->AsNumber();
			}
			Out = FLinearColor(Channels[0], Channels[1], Channels[2], Channels[3]);
			return true;
		}
		OutError = TEXT("colour must be a \"#RRGGBB\" string or an [r,g,b(,a)] array");
		return false;
	}
}
