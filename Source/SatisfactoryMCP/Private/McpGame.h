#pragma once

#include "CoreMinimal.h"
#include "McpTools.h"

class UWorld;
class FJsonObject;
class FJsonValue;

/** Shared helpers for tools defined in their own source files. */
namespace McpGame
{
	/** The running game world, or null on the main menu. */
	UWorld* GetGameWorld();

	/** Runs Fn on the game thread and waits for it; false if it did not finish within TimeoutSec. */
	bool RunOnGameThread(TFunction<void()> Fn, float TimeoutSec = 15.f);

	/** A successful result whose text is Obj as JSON. */
	FMcpToolResult Ok(const TSharedRef<FJsonObject>& Obj);

	/** A failed result: {"error": Message}. */
	FMcpToolResult Error(const FString& Message);

	/** Meters (the tools' unit) from Unreal units (centimeters), and back. */
	inline double ToMeters(double Cm) { return Cm / 100.0; }
	inline double ToCm(double Meters) { return Meters * 100.0; }

	/** Reads an optional number field; Out keeps its value when the field is absent. */
	bool ReadNumber(const TSharedPtr<FJsonObject>& Args, const TCHAR* Field, double& Out);

	/** Reads x, y, z (meters) from Prefix + "x" etc.; false unless all three are present. */
	bool ReadPoint(const TSharedPtr<FJsonObject>& Args, const FString& Prefix, FVector& OutCm);

	/** A point as {"x","y","z"} in meters. */
	TSharedRef<FJsonObject> PointToJson(const FVector& Cm);

	/** A colour as {"rgba":[r,g,b,a] linear, "hex":"RRGGBBAA" sRGB}. */
	TSharedRef<FJsonObject> ColorToJson(const FLinearColor& Color);

	/** A colour from "#RRGGBB", "#RRGGBBAA" (sRGB) or [r,g,b] / [r,g,b,a] (linear, 0-1). */
	bool ColorFromJson(const TSharedPtr<FJsonValue>& Value, FLinearColor& Out, FString& OutError);
}
