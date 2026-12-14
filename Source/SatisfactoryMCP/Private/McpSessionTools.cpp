// The session: pausing, the game's own save list and loading a save, and the game's rules
// (no build cost, flight, god mode, no unlock cost, no power, no fuel cost, instant alternate
// recipes, unlock-all, arachnids, creative mode), read and set.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "FGGameRulesSubsystem.h"
#include "FGGameState.h"
#include "FGPlayerState.h"
#include "FGSaveManagerInterface.h"
#include "FGSaveSystem.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "UObject/UnrealType.h"

namespace
{
	AFGPlayerState* SessionLocalPlayerState(UWorld* World)
	{
		APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0);
		return PC ? PC->GetPlayerState<AFGPlayerState>() : nullptr;
	}

	void SessionSetRuleBit(const TSharedRef<FJsonObject>& J, AFGGameRulesSubsystem* Rules, const TCHAR* Field, const TCHAR* Key)
	{
		FBoolProperty* Prop = FindFProperty<FBoolProperty>(AFGGameRulesSubsystem::StaticClass(), Field);
		if (Prop)
		{
			J->SetBoolField(Key, Prop->GetPropertyValue_InContainer(Rules));
		}
	}

	TSharedRef<FJsonObject> SessionRulesJson(UWorld* World)
	{
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetBoolField(TEXT("paused"), UGameplayStatics::IsGamePaused(World));
		if (AFGPlayerState* PS = SessionLocalPlayerState(World))
		{
			const FPlayerRules& P = PS->GetPlayerRules();
			TSharedRef<FJsonObject> Player = MakeShared<FJsonObject>();
			Player->SetBoolField(TEXT("noBuildCost"), P.NoBuildCost);
			Player->SetBoolField(TEXT("flightMode"), P.FlightMode);
			Player->SetBoolField(TEXT("godMode"), P.GodMode);
			J->SetObjectField(TEXT("player"), Player);
		}
		TSharedRef<FJsonObject> WorldRules = MakeShared<FJsonObject>();
		if (AFGGameState* GS = World->GetGameState<AFGGameState>())
		{
			J->SetStringField(TEXT("session"), GS->GetSessionName());
			WorldRules->SetBoolField(TEXT("creativeMode"), GS->IsCreativeModeEnabled());
			WorldRules->SetBoolField(TEXT("noPower"), GS->GetCheatNoPower());
			WorldRules->SetBoolField(TEXT("noFuelCost"), GS->GetCheatNoFuel());
			WorldRules->SetBoolField(TEXT("cheatNoCost"), GS->GetCheatNoCost());
		}
		if (AFGGameRulesSubsystem* Rules = AFGGameRulesSubsystem::Get(World))
		{
			WorldRules->SetBoolField(TEXT("noUnlockCost"), Rules->GetNoUnlockCost());
			SessionSetRuleBit(WorldRules, Rules, TEXT("mUnlockInstantAltRecipes"), TEXT("instantAltRecipes"));
			SessionSetRuleBit(WorldRules, Rules, TEXT("mUnlockAllMilestoneSchematics"), TEXT("unlockedAllMilestones"));
			SessionSetRuleBit(WorldRules, Rules, TEXT("mUnlockAllResourceSinkSchematics"), TEXT("unlockedAllSinkShop"));
			SessionSetRuleBit(WorldRules, Rules, TEXT("mUnlockAllResearchSchematics"), TEXT("unlockedAllResearch"));
			SessionSetRuleBit(WorldRules, Rules, TEXT("mDisableArachnidCreatures"), TEXT("arachnidsDisabled"));
		}
		J->SetObjectField(TEXT("world"), WorldRules);
		return J;
	}

	/** Calls a one-bool UFUNCTION by name, for setters the game declares private but exposes as a server call. */
	bool SessionCallBoolFunction(UObject* Target, const TCHAR* FunctionName, bool bValue, FString& OutError)
	{
		UFunction* Fn = Target->FindFunction(FunctionName);
		if (!Fn)
		{
			OutError = FString::Printf(TEXT("%s not found on %s"), FunctionName, *Target->GetClass()->GetName());
			return false;
		}
		FBoolProperty* Param = nullptr;
		for (TFieldIterator<FProperty> It(Fn); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			Param = CastField<FBoolProperty>(*It);
			break;
		}
		if (!Param || Fn->NumParms != 1)
		{
			OutError = FString::Printf(TEXT("%s does not take one bool"), FunctionName);
			return false;
		}
		uint8* Buffer = (uint8*)FMemory_Alloca(FMath::Max<int32>(Fn->ParmsSize, 1));
		FMemory::Memzero(Buffer, FMath::Max<int32>(Fn->ParmsSize, 1));
		Param->SetPropertyValue_InContainer(Buffer, bValue);
		Target->ProcessEvent(Fn, Buffer);
		return true;
	}

	TSharedRef<FJsonObject> SessionSaveJson(const FSaveHeader& H)
	{
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetStringField(TEXT("saveName"), H.SaveName);
		J->SetStringField(TEXT("sessionName"), H.SessionName);
		J->SetStringField(TEXT("savedAt"), H.SaveDateTime.ToIso8601());
		J->SetNumberField(TEXT("playHours"), FMath::RoundToDouble(H.PlayDurationSeconds / 36.0) / 100.0);
		J->SetNumberField(TEXT("buildVersion"), H.BuildVersion);
		J->SetStringField(TEXT("mapName"), H.MapName);
		return J;
	}

	FMcpToolResult ToolPauseGame(const TSharedPtr<FJsonObject>& Args)
	{
		bool bPaused = false;
		if (!Args->TryGetBoolField(TEXT("paused"), bPaused))
		{
			return McpGame::Error(TEXT("paused (true or false) is required"));
		}
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, bPaused, &Result]()
		{
			const bool bBefore = UGameplayStatics::IsGamePaused(World);
			const bool bAccepted = UGameplayStatics::SetGamePaused(World, bPaused);
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetBoolField(TEXT("pausedBefore"), bBefore);
			Out->SetBoolField(TEXT("accepted"), bAccepted);
			Out->SetBoolField(TEXT("paused"), UGameplayStatics::IsGamePaused(World));
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolGameSaves(const TSharedPtr<FJsonObject>& Args)
	{
		FString Filter;
		Args->TryGetStringField(TEXT("filter"), Filter);
		double Limit = 30;
		McpGame::ReadNumber(Args, TEXT("limit"), Limit);
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, Filter, Limit, &Result]()
		{
			UFGSaveSystem* Saves = UFGSaveSystem::Get(World);
			if (!Saves)
			{
				Result = McpGame::Error(TEXT("the save system is not available"));
				return;
			}
			TArray<FSaveHeader> Headers = Saves->NativeEnumerateSaveGamesSync();
			if (!Filter.IsEmpty())
			{
				Headers.RemoveAll([&Filter](const FSaveHeader& H)
				{
					return !H.SaveName.Contains(Filter) && !H.SessionName.Contains(Filter);
				});
			}
			Headers.Sort([](const FSaveHeader& A, const FSaveHeader& B) { return A.SaveDateTime > B.SaveDateTime; });
			TArray<TSharedPtr<FJsonValue>> List;
			for (int32 i = 0; i < Headers.Num() && i < (int32)Limit; ++i)
			{
				List.Add(MakeShared<FJsonValueObject>(SessionSaveJson(Headers[i])));
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			if (AFGGameState* GS = World->GetGameState<AFGGameState>())
			{
				Out->SetStringField(TEXT("currentSession"), GS->GetSessionName());
			}
			Out->SetNumberField(TEXT("matched"), Headers.Num());
			Out->SetArrayField(TEXT("saves"), List);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolLoadGame(const TSharedPtr<FJsonObject>& Args)
	{
		FString SaveName;
		if (!Args->TryGetStringField(TEXT("save_name"), SaveName) || SaveName.IsEmpty())
		{
			return McpGame::Error(TEXT("save_name is required (a saveName from game_saves)"));
		}
		bool bAdvanced = false;
		Args->TryGetBoolField(TEXT("advanced_game_settings"), bAdvanced);
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, SaveName, bAdvanced, &Result]()
		{
			UFGSaveSystem* Saves = UFGSaveSystem::Get(World);
			if (!Saves)
			{
				Result = McpGame::Error(TEXT("the save system is not available"));
				return;
			}
			const TArray<FSaveHeader> Headers = Saves->NativeEnumerateSaveGamesSync();
			const FSaveHeader* Found = Headers.FindByPredicate([&SaveName](const FSaveHeader& H) { return H.SaveName.Equals(SaveName, ESearchCase::CaseSensitive); });
			if (!Found)
			{
				Found = Headers.FindByPredicate([&SaveName](const FSaveHeader& H) { return H.SaveName.Equals(SaveName, ESearchCase::IgnoreCase); });
			}
			if (!Found)
			{
				TArray<TSharedPtr<FJsonValue>> Near;
				for (const FSaveHeader& H : Headers)
				{
					if (Near.Num() < 12 && (H.SaveName.Contains(SaveName) || SaveName.Contains(H.SaveName)))
					{
						Near.Add(MakeShared<FJsonValueString>(H.SaveName));
					}
				}
				TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("error"), FString::Printf(TEXT("no save named %s"), *SaveName));
				Out->SetArrayField(TEXT("nearMatches"), Near);
				Result = McpGame::Ok(Out);
				Result.bIsError = true;
				return;
			}
			if (!UGameplayStatics::GetPlayerController(World, 0))
			{
				Result = McpGame::Error(TEXT("no local player to load the save for"));
				return;
			}
			const FSaveHeader Header = *Found;
			FLoadSaveFileParameters Params;
			Params.bEnableAdvancedGameSettings = bAdvanced;
			const TWeakObjectPtr<UWorld> WeakWorld(World);
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakWorld, Header, Params](float)
			{
				UWorld* W = WeakWorld.Get();
				if (!W)
				{
					return false;
				}
				UFGSaveSystem* S = UFGSaveSystem::Get(W);
				APlayerController* PC = UGameplayStatics::GetPlayerController(W, 0);
				if (S && PC)
				{
					S->LoadSaveFile(Header, Params, PC);
				}
				return false;
			}), 0.5f);
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetObjectField(TEXT("loading"), SessionSaveJson(Header));
			Out->SetBoolField(TEXT("advancedGameSettings"), bAdvanced);
			Out->SetStringField(TEXT("note"), TEXT("the load starts in half a second; the current world is not saved first, and this server is unreachable until the new world is up"));
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolGameRules(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, &Result]()
		{
			Result = McpGame::Ok(SessionRulesJson(World));
		});
		return Result;
	}

	FMcpToolResult ToolSetGameRules(const TSharedPtr<FJsonObject>& Args)
	{
		struct FFlag { const TCHAR* Arg; bool bGiven = false; bool bValue = false; };
		FFlag NoBuildCost{TEXT("no_build_cost")};
		FFlag Flight{TEXT("flight_mode")};
		FFlag God{TEXT("god_mode")};
		FFlag NoUnlockCost{TEXT("no_unlock_cost")};
		FFlag NoPower{TEXT("no_power")};
		FFlag NoFuel{TEXT("no_fuel_cost")};
		FFlag InstantAlts{TEXT("instant_alt_recipes")};
		FFlag NoArachnids{TEXT("arachnids_disabled")};
		FFlag Creative{TEXT("creative_mode")};
		FFlag* Flags[] = {&NoBuildCost, &Flight, &God, &NoUnlockCost, &NoPower, &NoFuel, &InstantAlts, &NoArachnids, &Creative};
		bool bAny = false;
		for (FFlag* F : Flags)
		{
			F->bGiven = Args->TryGetBoolField(F->Arg, F->bValue);
			bAny |= F->bGiven;
		}
		TArray<FString> UnlockAll;
		const TArray<TSharedPtr<FJsonValue>>* UnlockValues = nullptr;
		if (Args->TryGetArrayField(TEXT("unlock_all"), UnlockValues))
		{
			for (const TSharedPtr<FJsonValue>& V : *UnlockValues)
			{
				const FString S = V->AsString();
				if (S != TEXT("milestones") && S != TEXT("sink") && S != TEXT("research"))
				{
					return McpGame::Error(FString::Printf(TEXT("unlock_all takes milestones, sink, research; got %s"), *S));
				}
				UnlockAll.Add(S);
			}
			bAny |= UnlockAll.Num() > 0;
		}
		if (Creative.bGiven && !Creative.bValue)
		{
			return McpGame::Error(TEXT("creative_mode can only be turned on; the game has no way to turn it off"));
		}
		if (!bAny)
		{
			return McpGame::Error(TEXT("nothing to set: give one or more of no_build_cost, flight_mode, god_mode, no_unlock_cost, no_power, no_fuel_cost, instant_alt_recipes, arachnids_disabled, creative_mode, unlock_all"));
		}
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([=, &Result]()
		{
			TSharedRef<FJsonObject> Before = SessionRulesJson(World);
			TArray<TSharedPtr<FJsonValue>> Problems;
			AFGPlayerState* PS = SessionLocalPlayerState(World);
			if ((NoBuildCost.bGiven || Flight.bGiven || God.bGiven) && !PS)
			{
				Problems.Add(MakeShared<FJsonValueString>(TEXT("no local player state: player rules not set")));
			}
			if (PS)
			{
				if (NoBuildCost.bGiven)
				{
					FString Err;
					if (!SessionCallBoolFunction(PS, TEXT("Server_SetNoBuildCost"), NoBuildCost.bValue, Err))
					{
						Problems.Add(MakeShared<FJsonValueString>(Err));
					}
				}
				if (Flight.bGiven)
				{
					PS->SetFlightMode(Flight.bValue);
				}
				if (God.bGiven)
				{
					PS->SetGodMode(God.bValue);
				}
			}
			AFGGameState* GS = World->GetGameState<AFGGameState>();
			if (Creative.bGiven)
			{
				if (GS)
				{
					GS->SetCreativeModeEnabled();
				}
				else
				{
					Problems.Add(MakeShared<FJsonValueString>(TEXT("no game state: creative mode not set")));
				}
			}
			AFGGameRulesSubsystem* Rules = AFGGameRulesSubsystem::Get(World);
			const bool bWorldRule = NoUnlockCost.bGiven || NoPower.bGiven || NoFuel.bGiven || InstantAlts.bGiven || NoArachnids.bGiven || UnlockAll.Num() > 0;
			if (bWorldRule && !Rules)
			{
				Problems.Add(MakeShared<FJsonValueString>(TEXT("no game rules subsystem: world rules not set")));
			}
			if (Rules)
			{
				if (NoUnlockCost.bGiven)
				{
					Rules->SetNoUnlockCost(NoUnlockCost.bValue);
				}
				if (NoPower.bGiven)
				{
					Rules->SetNoPower(NoPower.bValue);
				}
				if (NoFuel.bGiven)
				{
					Rules->SetNoFuelCost(NoFuel.bValue);
				}
				if (InstantAlts.bGiven)
				{
					Rules->UnlockInstantAltRecipes(InstantAlts.bValue);
				}
				if (NoArachnids.bGiven)
				{
					Rules->SetArachnidCreaturesDisabled(NoArachnids.bValue);
				}
				for (const FString& U : UnlockAll)
				{
					if (U == TEXT("milestones"))
					{
						Rules->UnlockAllMileStoneSchematics();
					}
					else if (U == TEXT("sink"))
					{
						Rules->UnlockAllResourceSinkSchematics();
					}
					else
					{
						Rules->UnlockAllResearchSchematics();
					}
				}
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetObjectField(TEXT("before"), Before);
			Out->SetObjectField(TEXT("after"), SessionRulesJson(World));
			if (Problems.Num() > 0)
			{
				Out->SetArrayField(TEXT("problems"), Problems);
			}
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolRegistrar RegisterPauseGame({
		TEXT("pause_game"),
		LR"json({"name":"pause_game","description":"Pause or resume the game world (no pause menu). paused: true or false (required). Returns pausedBefore, accepted (whether the game allowed it) and paused.","inputSchema":{"type":"object","properties":{"paused":{"type":"boolean"}},"required":["paused"]}})json",
		&ToolPauseGame});

	FMcpToolRegistrar RegisterGameSaves({
		TEXT("game_saves"),
		LR"json({"name":"game_saves","description":"The saves the game itself sees, newest first: saveName, sessionName, savedAt, playHours, buildVersion, mapName; plus currentSession and how many matched. Args: filter (part of a save or session name, case-sensitive), limit (default 30).","inputSchema":{"type":"object","properties":{"filter":{"type":"string"},"limit":{"type":"integer"}}}})json",
		&ToolGameSaves});

	FMcpToolRegistrar RegisterLoadGame({
		TEXT("load_game"),
		LR"json({"name":"load_game","description":"Load a save by its saveName from game_saves, the way the game's load menu does. The current world is not saved first (use save_game before if it should be). The load starts half a second after the reply; the server is unreachable until the new world is up. advanced_game_settings (default false) loads with the game's advanced game settings on. A name that is not found returns nearMatches.","inputSchema":{"type":"object","properties":{"save_name":{"type":"string"},"advanced_game_settings":{"type":"boolean"}},"required":["save_name"]}})json",
		&ToolLoadGame});

	FMcpToolRegistrar RegisterGameRules({
		TEXT("game_rules"),
		LR"json({"name":"game_rules","description":"The game's rules now: paused; session; player (noBuildCost, flightMode, godMode for the local player); world (creativeMode, noPower, noFuelCost, cheatNoCost, noUnlockCost, instantAltRecipes, unlockedAllMilestones, unlockedAllSinkShop, unlockedAllResearch, arachnidsDisabled).","inputSchema":{"type":"object","properties":{}}})json",
		&ToolGameRules});

	FMcpToolRegistrar RegisterSetGameRules({
		TEXT("set_game_rules"),
		LR"json({"name":"set_game_rules","description":"Set the game's rules; only the fields given change. Player (local player): no_build_cost, flight_mode, god_mode. World: no_unlock_cost, no_power, no_fuel_cost, instant_alt_recipes, arachnids_disabled (true/false each); creative_mode (true only: the game cannot turn it off); unlock_all: any of milestones, sink, research (unlocks every one of that kind; cannot be undone). Returns the rules before and after, and problems for any part that could not be set.","inputSchema":{"type":"object","properties":{"no_build_cost":{"type":"boolean"},"flight_mode":{"type":"boolean"},"god_mode":{"type":"boolean"},"no_unlock_cost":{"type":"boolean"},"no_power":{"type":"boolean"},"no_fuel_cost":{"type":"boolean"},"instant_alt_recipes":{"type":"boolean"},"arachnids_disabled":{"type":"boolean"},"creative_mode":{"type":"boolean"},"unlock_all":{"type":"array","items":{"type":"string","enum":["milestones","sink","research"]}}}}})json",
		&ToolSetGameRules});
}
