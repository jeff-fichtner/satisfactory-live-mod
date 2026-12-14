// Machines in detail: clock speed, power shards and somersloops, standby, productivity, the
// production cycle, input/output buffers and generator fuel; and setting clock, boost and standby.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Buildables/FGBuildableFactory.h"
#include "Buildables/FGBuildableGenerator.h"
#include "Buildables/FGBuildableGeneratorFuel.h"
#include "Buildables/FGBuildableManufacturer.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGCharacterPlayer.h"
#include "FGInventoryComponent.h"
#include "FGRecipe.h"
#include "GameFramework/PlayerController.h"
#include "Resources/FGItemDescriptor.h"
#include "Resources/FGPowerShardDescriptor.h"
#include "UObject/UObjectIterator.h"

namespace
{
	FString MachineItemName(TSubclassOf<UFGItemDescriptor> Cls)
	{
		return Cls ? UFGItemDescriptor::GetItemName(Cls).ToString() : FString();
	}

	// An inventory as {slots, items:[{slot, item, amount}]} with the empty slots left out.
	TSharedRef<FJsonObject> MachineInventoryJson(const UFGInventoryComponent* Inv)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		if (!Inv)
		{
			return Out;
		}
		Out->SetNumberField(TEXT("slots"), Inv->GetSizeLinear());
		TArray<TSharedPtr<FJsonValue>> Items;
		for (int32 i = 0; i < Inv->GetSizeLinear(); ++i)
		{
			FInventoryStack Stack;
			if (!Inv->GetStackFromIndex(i, Stack) || !Stack.HasItems())
			{
				continue;
			}
			TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
			E->SetNumberField(TEXT("slot"), i);
			E->SetStringField(TEXT("item"), MachineItemName(Stack.Item.GetItemClass()));
			E->SetNumberField(TEXT("amount"), Stack.NumItems);
			Items.Add(MakeShared<FJsonValueObject>(E));
		}
		Out->SetArrayField(TEXT("items"), Items);
		return Out;
	}

	TSharedRef<FJsonObject> MachineJson(AFGBuildableFactory* F, const FVector& From)
	{
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetStringField(TEXT("object"), F->GetPathName());
		J->SetStringField(TEXT("class"), F->GetClass()->GetName());
		J->SetObjectField(TEXT("at"), McpGame::PointToJson(F->GetActorLocation()));
		J->SetNumberField(TEXT("yaw"), F->GetActorRotation().Yaw);
		J->SetNumberField(TEXT("distance_m"), McpGame::ToMeters(FVector::Dist(F->GetActorLocation(), From)));

		TSharedRef<FJsonObject> Clock = MakeShared<FJsonObject>();
		Clock->SetNumberField(TEXT("currentPct"), F->GetCurrentPotential() * 100.0);
		Clock->SetNumberField(TEXT("pendingPct"), F->GetPendingPotential() * 100.0);
		Clock->SetNumberField(TEXT("minPct"), F->GetCurrentMinPotential() * 100.0);
		Clock->SetNumberField(TEXT("maxNowPct"), F->GetCurrentMaxPotential() * 100.0);
		Clock->SetNumberField(TEXT("maxWithShardsPct"), F->GetMaxPotential() * 100.0);
		Clock->SetBoolField(TEXT("canChange"), F->GetCanChangePotential());
		J->SetObjectField(TEXT("clock"), Clock);

		TSharedRef<FJsonObject> Boost = MakeShared<FJsonObject>();
		Boost->SetNumberField(TEXT("current"), F->GetCurrentProductionBoost());
		Boost->SetNumberField(TEXT("pending"), F->GetPendingProductionBoost());
		Boost->SetNumberField(TEXT("maxNow"), F->GetCurrentMaxProductionBoost());
		Boost->SetBoolField(TEXT("canChange"), F->CanChangeProductionBoost());
		J->SetObjectField(TEXT("boost"), Boost);

		J->SetObjectField(TEXT("shardSlots"), MachineInventoryJson(F->GetPotentialInventory()));
		J->SetBoolField(TEXT("producing"), F->IsProducing());
		J->SetBoolField(TEXT("standby"), F->IsProductionPaused());
		J->SetNumberField(TEXT("productivity"), F->GetProductivity());
		J->SetNumberField(TEXT("cycleSeconds"), F->GetProductionCycleTime());
		J->SetNumberField(TEXT("cycleProgress"), F->GetProductionProgress());
		J->SetNumberField(TEXT("powerUseMW"), F->GetProducingPowerConsumption());

		if (AFGBuildableManufacturer* M = Cast<AFGBuildableManufacturer>(F))
		{
			const TSubclassOf<UFGRecipe> Recipe = M->GetCurrentRecipe();
			J->SetStringField(TEXT("recipe"), Recipe ? UFGRecipe::GetRecipeName(Recipe).ToString() : FString());
			J->SetObjectField(TEXT("input"), MachineInventoryJson(M->GetInputInventory()));
			J->SetObjectField(TEXT("output"), MachineInventoryJson(M->GetOutputInventory()));
		}
		if (AFGBuildableGenerator* G = Cast<AFGBuildableGenerator>(F))
		{
			J->SetNumberField(TEXT("powerCapacityMW"), G->GetPowerProductionCapacity());
			J->SetNumberField(TEXT("powerCapacityDefaultMW"), G->GetDefaultPowerProductionCapacity());
		}
		if (AFGBuildableGeneratorFuel* GF = Cast<AFGBuildableGeneratorFuel>(F))
		{
			J->SetStringField(TEXT("fuelBurning"), MachineItemName(GF->GetCurrentFuelClass()));
			J->SetNumberField(TEXT("fuelLeftInPiece"), GF->GetFuelAmount());
			J->SetObjectField(TEXT("fuel"), MachineInventoryJson(GF->GetFuelInventory()));
			J->SetStringField(TEXT("supplement"), MachineItemName(GF->GetSupplementalResourceClass()));
		}
		return J;
	}

	// The machines within Radius of a point, nearest first, optionally only classes containing Filter.
	TArray<AFGBuildableFactory*> MachinesNear(UWorld* World, const FVector& At, double RadiusCm, const FString& Filter)
	{
		TArray<AFGBuildableFactory*> Found;
		for (TActorIterator<AFGBuildableFactory> It(World); It; ++It)
		{
			AFGBuildableFactory* F = *It;
			if (!IsValid(F) || F->GetIsLightweightTemporary())
			{
				continue;
			}
			if (FVector::DistSquared(F->GetActorLocation(), At) > RadiusCm * RadiusCm)
			{
				continue;
			}
			if (!Filter.IsEmpty() && !F->GetClass()->GetName().Contains(Filter, ESearchCase::IgnoreCase))
			{
				continue;
			}
			Found.Add(F);
		}
		Found.Sort([&At](const AFGBuildableFactory& A, const AFGBuildableFactory& B)
		{
			return FVector::DistSquared(A.GetActorLocation(), At) < FVector::DistSquared(B.GetActorLocation(), At);
		});
		return Found;
	}

	// The shard item of a type (power shard for clock speed, somersloop for boost).
	TSubclassOf<UFGPowerShardDescriptor> ShardOfType(EPowerShardType Type)
	{
		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* Cls = *It;
			if (!Cls->IsChildOf(UFGPowerShardDescriptor::StaticClass()) || Cls->HasAnyClassFlags(CLASS_Abstract))
			{
				continue;
			}
			if (Cls->GetName().StartsWith(TEXT("SKEL_")) || Cls->GetName().StartsWith(TEXT("REINST_")))
			{
				continue;
			}
			if (UFGPowerShardDescriptor::GetPowerShardType(Cls) == Type)
			{
				return Cls;
			}
		}
		return nullptr;
	}

	FMcpToolResult ToolMachineDetails(const TSharedPtr<FJsonObject>& Args)
	{
		FVector At;
		if (!McpGame::ReadPoint(Args, TEXT("near_"), At))
		{
			return McpGame::Error(TEXT("near_x, near_y, near_z (meters) required"));
		}
		double Radius = 10;
		McpGame::ReadNumber(Args, TEXT("radius_m"), Radius);
		double Limit = 10;
		McpGame::ReadNumber(Args, TEXT("limit"), Limit);
		FString Filter;
		Args->TryGetStringField(TEXT("class"), Filter);
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, At, Radius, Limit, Filter, &Result]()
		{
			const TArray<AFGBuildableFactory*> Found = MachinesNear(World, At, McpGame::ToCm(Radius), Filter);
			TArray<TSharedPtr<FJsonValue>> List;
			for (int32 i = 0; i < Found.Num() && i < (int32)Limit; ++i)
			{
				List.Add(MakeShared<FJsonValueObject>(MachineJson(Found[i], At)));
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetNumberField(TEXT("matched"), Found.Num());
			Out->SetArrayField(TEXT("machines"), List);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolSetMachine(const TSharedPtr<FJsonObject>& Args)
	{
		FString ObjectPath;
		Args->TryGetStringField(TEXT("object"), ObjectPath);
		FVector At = FVector::ZeroVector;
		const bool bAt = McpGame::ReadPoint(Args, TEXT(""), At);
		if (ObjectPath.IsEmpty() && !bAt)
		{
			return McpGame::Error(TEXT("object (a path from machine_details) or x, y, z (meters) required"));
		}
		double Radius = 5;
		McpGame::ReadNumber(Args, TEXT("radius_m"), Radius);
		FString Filter;
		Args->TryGetStringField(TEXT("class"), Filter);
		double ClockPct = -1;
		const bool bClock = McpGame::ReadNumber(Args, TEXT("clock"), ClockPct);
		double Boost = -1;
		const bool bBoost = McpGame::ReadNumber(Args, TEXT("boost"), Boost);
		bool bStandby = false;
		const bool bHasStandby = Args->TryGetBoolField(TEXT("standby"), bStandby);
		bool bFromPlayer = false;
		Args->TryGetBoolField(TEXT("shards_from_player"), bFromPlayer);
		if (!bClock && !bBoost && !bHasStandby)
		{
			return McpGame::Error(TEXT("nothing to set: give clock, boost or standby"));
		}
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([=, &Result]()
		{
			AFGBuildableFactory* F = nullptr;
			if (!ObjectPath.IsEmpty())
			{
				F = FindObject<AFGBuildableFactory>(nullptr, *ObjectPath);
			}
			else
			{
				const TArray<AFGBuildableFactory*> Found = MachinesNear(World, At, McpGame::ToCm(Radius), Filter);
				F = Found.Num() > 0 ? Found[0] : nullptr;
			}
			if (!IsValid(F))
			{
				Result = McpGame::Error(TEXT("no machine found there"));
				return;
			}
			const TSharedRef<FJsonObject> Before = MachineJson(F, F->GetActorLocation());

			TSharedRef<FJsonObject> Shards = MakeShared<FJsonObject>();
			if (bFromPlayer && (bClock || bBoost))
			{
				// The game's own auto-fill: moves shards and somersloops between the player's
				// inventory and the machine's slots until the targets can be reached.
				APlayerController* PC = World->GetFirstPlayerController();
				AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
				if (!Char)
				{
					Result = McpGame::Error(TEXT("no player to take shards from"));
					return;
				}
				TMap<EPowerShardType, TPair<TSubclassOf<UFGPowerShardDescriptor>, float>> Targets;
				if (bClock)
				{
					Targets.Add(EPowerShardType::PST_Overclock, TPair<TSubclassOf<UFGPowerShardDescriptor>, float>(ShardOfType(EPowerShardType::PST_Overclock), (float)(ClockPct / 100.0)));
				}
				if (bBoost)
				{
					Targets.Add(EPowerShardType::PST_ProductionBoost, TPair<TSubclassOf<UFGPowerShardDescriptor>, float>(ShardOfType(EPowerShardType::PST_ProductionBoost), (float)Boost));
				}
				TMap<EPowerShardType, float> Reached;
				F->TryFillPotentialInventory(Char, Targets, Reached, false);
				if (const float* R = Reached.Find(EPowerShardType::PST_Overclock))
				{
					Shards->SetNumberField(TEXT("clockReachablePct"), *R * 100.0);
				}
				if (const float* R = Reached.Find(EPowerShardType::PST_ProductionBoost))
				{
					Shards->SetNumberField(TEXT("boostReachable"), *R);
				}
			}
			if (bClock)
			{
				F->SetPendingPotential((float)(ClockPct / 100.0));
			}
			if (bBoost)
			{
				F->SetPendingProductionBoost((float)Boost);
			}
			if (bHasStandby)
			{
				F->SetIsProductionPaused(bStandby);
			}

			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetObjectField(TEXT("before"), Before);
			Out->SetObjectField(TEXT("after"), MachineJson(F, F->GetActorLocation()));
			if (Shards->Values.Num() > 0)
			{
				Out->SetObjectField(TEXT("shards"), Shards);
			}
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolRegistrar RegisterMachineDetails({
		TEXT("machine_details"),
		LR"json({"name":"machine_details","description":"Machines (anything with a production state: manufacturers, extractors, generators) near a point, nearest first, in full: object path, class, at, yaw, clock (current/pending/min/maxNow/maxWithShards percent, canChange), boost (somersloop production boost: current, pending, maxNow), shardSlots, producing, standby, productivity, cycleSeconds, cycleProgress, powerUseMW; manufacturers add recipe, input and output buffers; generators add power capacity; fuel generators add fuel burning, fuel left in the piece, fuel inventory and supplement. Args: near_x,near_y,near_z (meters, required), radius_m (default 10), class (part of the class name), limit (default 10).","inputSchema":{"type":"object","properties":{"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"class":{"type":"string"},"limit":{"type":"integer"}},"required":["near_x","near_y","near_z"]}})json",
		&ToolMachineDetails});

	FMcpToolRegistrar RegisterSetMachine({
		TEXT("set_machine"),
		LR"json({"name":"set_machine","description":"Set a machine's clock speed, somersloop production boost and standby. The machine: object (path from machine_details) or the nearest to x,y,z within radius_m (default 5), optionally of a class. Args: clock (percent, e.g. 250), boost (multiplier, e.g. 2 for double), standby (true pauses it, false resumes), shards_from_player (bool: first move power shards and somersloops between the player's inventory and the machine, as the game's own auto-fill does, so the clock and boost can be reached). The game limits clock to what the installed shards allow; read after.clock to see what was applied. Returns before and after (as machine_details) and, with shards_from_player, what the shards could reach.","inputSchema":{"type":"object","properties":{"object":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"class":{"type":"string"},"clock":{"type":"number"},"boost":{"type":"number"},"standby":{"type":"boolean"},"shards_from_player":{"type":"boolean"}}}})json",
		&ToolSetMachine});
}
