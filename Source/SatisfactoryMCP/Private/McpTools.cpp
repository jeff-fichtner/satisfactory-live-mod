#include "McpTools.h"

#include "Async/Async.h"
#include "HAL/PlatformProcess.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"
#include "CollisionQueryParams.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"

#include "FGCharacterPlayer.h"
#include "FGDropPod.h"
#include "FGHealthComponent.h"
#include "Buildables/FGBuildable.h"
#include "Buildables/FGBuildableStorage.h"
#include "Buildables/FGBuildableGeneratorFuel.h"
#include "FGInventoryComponent.h"
#include "FGDismantleInterface.h"
#include "FGItemPickup_Spawnable.h"
#include "FGRecipe.h"
#include "ItemAmount.h"
#include "Resources/FGItemDescriptor.h"
#include "Resources/FGBuildDescriptor.h"
#include "Resources/FGBuildingDescriptor.h"
#include "Resources/FGResourceDescriptor.h"
#include "Resources/FGResourceNode.h"
#include "FGBuildableSubsystem.h" // FNetConstructionID lives here
#include "FGLightweightBuildableSubsystem.h"
#include "FGGamePhaseManager.h"
#include "McpToolRegistry.h"
#include "FGGameState.h"
#include "FGSaveSession.h"
#include "Buildables/FGBuildableFactory.h"
#include "Buildables/FGBuildableManufacturer.h"
#include "Buildables/FGBuildableWaterPump.h"
#include "FGFactoryConnectionComponent.h"
#include "FGPipeConnectionComponent.h"
#include "FGPipeConnectionComponentHyper.h"
#include "FGRailroadTrackConnectionComponent.h"
#include "Buildables/FGBuildableConveyorBase.h"
#include "Buildables/FGBuildableConveyorBelt.h"
#include "Buildables/FGBuildableConveyorLift.h"
#include "FGBuildGunModeDescriptor.h"
#include "FGBlueprintSettings.h"
#include "FGBlueprintSubsystem.h"
#include "FGFactoryBlueprintTypes.h"
#include "Hologram/FGBlueprintHologram.h"
#include "Hologram/FGHologramBuildModeDescriptor.h"
#include "Buildables/FGBuildablePipeHyper.h"
#include "Buildables/FGBuildablePipeline.h"
#include "Buildables/FGBuildableRailroadTrack.h"
#include "Hologram/FGConveyorAttachmentHologram.h"
#include "Hologram/FGPipelineAttachmentHologram.h"

#include "Hologram/FGHologram.h"
#include "Hologram/FGBuildableHologram.h"
#include "Hologram/FGSplineHologram.h"
#include "Hologram/FGConveyorLiftHologram.h"
#include "Hologram/FGPoleHologram.h"
#include "Components/SplineComponent.h"
#include "Hologram/FGWireHologram.h"
#include "Hologram/FGResourceExtractorHologram.h"
#include "FGDestructibleActor.h"
#include "FGConstructDisqualifier.h"

#include <atomic>
#include "Buildables/FGBuildableGenerator.h"
#include "Buildables/FGBuildableWire.h"
#include "Buildables/FGBuildablePowerPole.h"
#include "FGPowerConnectionComponent.h"
#include "FGPowerInfoComponent.h"
#include "UObject/UnrealType.h"
#include "FGRailroadSubsystem.h"
#include "FGRailroadTimeTable.h"
#include "FGTrain.h"
#include "FGTrainStationIdentifier.h"
#include "FGTrainDockingRules.h"
#include "FGLocomotive.h"
#include "FGRailroadVehicle.h"

namespace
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

	bool RunOnGameThread(TFunction<void()> Fn, float TimeoutSec = 15.f)
	{
		auto Done = MakeShared<std::atomic<bool>>(false);
		AsyncTask(ENamedThreads::GameThread, [Fn, Done]()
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

	TSharedPtr<FJsonObject> ParseArgs(const FString& ArgsJson)
	{
		if (ArgsJson.IsEmpty())
		{
			return MakeShared<FJsonObject>();
		}
		TSharedPtr<FJsonObject> Obj;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(ArgsJson);
		FJsonSerializer::Deserialize(Reader, Obj);
		return Obj.IsValid() ? Obj : MakeShared<FJsonObject>();
	}

	// ---- tool implementations (run on game thread) ----

	FMcpToolResult ToolGetPlayerState()
	{
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &Result]()
		{
			APlayerController* PC = World->GetFirstPlayerController();
			APawn* Pawn = PC ? PC->GetPawn() : nullptr;
			if (!Pawn)
			{
				Result = TEXT("{\"error\":\"no player pawn\"}");
				return;
			}
			const FVector Loc = Pawn->GetActorLocation();
			const FRotator Rot = Pawn->GetActorRotation();
			FString HealthJson = TEXT("null");
			if (AFGCharacterPlayer* Char = Cast<AFGCharacterPlayer>(Pawn))
			{
				if (const UFGHealthComponent* HC = Char->GetHealthComponent())
				{
					HealthJson = FString::Printf(TEXT("%.1f"), HC->GetCurrentHealth());
				}
			}
			const FVector Vel = Pawn->GetVelocity();
			Result = FString::Printf(
				TEXT("{\"positionMeters\":{\"x\":%.2f,\"y\":%.2f,\"z\":%.2f},\"yawDegrees\":%.1f,\"health\":%s,\"velocityCmPerSec\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f}}"),
				Loc.X / 100.0, Loc.Y / 100.0, Loc.Z / 100.0, Rot.Yaw, *HealthJson,
				Vel.X, Vel.Y, Vel.Z);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolListBuildables(const TSharedPtr<FJsonObject>& Args)
	{
		int32 MaxCount = 100;
		Args->TryGetNumberField(TEXT("max"), MaxCount);
		MaxCount = FMath::Clamp(MaxCount, 1, 1000);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}

		FString Result;
		RunOnGameThread([&World, MaxCount, &Result]()
		{
			TArray<TSharedPtr<FJsonValue>> Items;
			int32 Total = 0;
			for (TActorIterator<AFGBuildable> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				++Total;
				if (Items.Num() < MaxCount)
				{
					AFGBuildable* B = *It;
					if (!B || !IsValid(B) || B->IsValidLowLevelFast(true) == false) continue;
					const FVector Loc = B->GetActorLocation();
					TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
					Item->SetStringField(TEXT("class"), B->GetClass()->GetName());
					Item->SetNumberField(TEXT("x"), Loc.X / 100.0);
					Item->SetNumberField(TEXT("y"), Loc.Y / 100.0);
					Item->SetNumberField(TEXT("z"), Loc.Z / 100.0);
					Item->SetBoolField(TEXT("hidden"), B->IsHidden());
					Items.Add(MakeShared<FJsonValueObject>(Item));
				}
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalBuildables"), Total);
			Root->SetArrayField(TEXT("items"), Items);
			FString Out;
			TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
			FJsonSerializer::Serialize(Root, Writer);
			Result = MoveTemp(Out);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FString ItemName(TSubclassOf<UFGItemDescriptor> Cls)
	{
		return Cls ? UFGItemDescriptor::GetItemName(Cls).ToString() : FString(TEXT("Unknown"));
	}

	TSharedPtr<FJsonObject> StackToJson(const FInventoryStack& S)
	{
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetStringField(TEXT("item"), ItemName(S.Item.GetItemClass()));
		J->SetNumberField(TEXT("count"), S.NumItems);
		return J;
	}

	TArray<TSharedPtr<FJsonValue>> StacksToJson(const TArray<FInventoryStack>& Stacks)
	{
		TArray<TSharedPtr<FJsonValue>> Arr;
		for (const FInventoryStack& S : Stacks)
		{
			if (S.HasItems())
			{
				Arr.Add(MakeShared<FJsonValueObject>(StackToJson(S)));
			}
		}
		return Arr;
	}

	FString LowerUnicode(const FString& S)
	{
		// Shipping builds lowercase only ASCII (ToLower and ESearchCase::IgnoreCase alike);
		// do non-ASCII uppercase (Cyrillic A-Ya / Yo range) by hand, then let ToLower handle the rest.
		FString Out = S;
		for (TCHAR& C : Out)
		{
			if (C >= 0x0410 && C <= 0x042F) { C = static_cast<TCHAR>(C + 0x20); }
			else if (C == 0x0401) { C = 0x0451; }
		}
		return Out.ToLower();
	}

	FString FinishJson(TSharedRef<FJsonObject> Root)
	{
		FString Out;
		const TSharedRef<TJsonWriter<>> W = TJsonWriterFactory<>::Create(&Out);
		FJsonSerializer::Serialize(Root, W);
		return Out;
	}

	FMcpToolResult ToolBuildablesSummary()
	{
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &Result]()
		{
			TMap<FString, int32> Counts;
			int32 Total = 0;
			for (TActorIterator<AFGBuildable> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				++Total;
				Counts.FindOrAdd((*It)->GetClass()->GetName())++;
			}
			TArray<TPair<FString, int32>> Pairs;
			for (auto& P : Counts)
			{
				Pairs.Add(P);
			}
			Pairs.Sort([](const TPair<FString, int32>& A, const TPair<FString, int32>& B) { return A.Value > B.Value; });
			TArray<TSharedPtr<FJsonValue>> Arr;
			for (const auto& P : Pairs)
			{
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("class"), P.Key);
				J->SetNumberField(TEXT("count"), P.Value);
				Arr.Add(MakeShared<FJsonValueObject>(J));
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalBuildables"), Total);
			Root->SetArrayField(TEXT("byClass"), Arr);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolFindBuildables(const TSharedPtr<FJsonObject>& Args)
	{
		FString NameFilter;
		Args->TryGetStringField(TEXT("name"), NameFilter);
		NameFilter = NameFilter.ToLower();
		// near_x and near_y place the search; near_z is optional, and without it the radius
		// is measured flat.
		double NX = 0, NY = 0, NZ = 0;
		const bool bNear = Args->TryGetNumberField(TEXT("near_x"), NX)
			&& Args->TryGetNumberField(TEXT("near_y"), NY);
		const bool bNearZ = Args->TryGetNumberField(TEXT("near_z"), NZ);
		double Radius = 100.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);
		int32 Limit = 50;
		Args->TryGetNumberField(TEXT("limit"), Limit);
		Limit = FMath::Clamp(Limit, 1, 500);
		bool bLightweight = true;
		Args->TryGetBoolField(TEXT("include_lightweight"), bLightweight);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &NameFilter, bNear, bNearZ, NX, NY, NZ, Radius, Limit, bLightweight, &Result]()
		{
			const FVector Center(NX * 100.0, NY * 100.0, NZ * 100.0);
			auto DistCm = [bNearZ, &Center](const FVector& L) { return bNearZ ? FVector::Dist(L, Center) : FVector::Dist2D(L, Center); };
			// Every match with its distance; the nearest are returned first when a point is given.
			TArray<TPair<double, TSharedPtr<FJsonObject>>> Found;
			int32 Matches = 0;
			for (TActorIterator<AFGBuildable> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				// Stand-ins the game spawns for lightweight pieces (parked far below the map
				// when unused); the pieces themselves are listed from the subsystem below.
				if ((*It)->GetIsLightweightTemporary()) continue;
				const FString Cls = (*It)->GetClass()->GetName();
				if (!NameFilter.IsEmpty() && !Cls.Contains(NameFilter, ESearchCase::IgnoreCase))
				{
					continue;
				}
				const FVector Loc = (*It)->GetActorLocation();
				if (bNear && DistCm(Loc) > Radius * 100.0)
				{
					continue;
				}
				++Matches;
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("class"), Cls);
				J->SetNumberField(TEXT("x"), Loc.X / 100.0);
				J->SetNumberField(TEXT("y"), Loc.Y / 100.0);
				J->SetNumberField(TEXT("z"), Loc.Z / 100.0);
				J->SetNumberField(TEXT("yaw"), (*It)->GetActorRotation().Yaw);
				J->SetStringField(TEXT("object"), (*It)->GetPathName());
				Found.Add({bNear ? DistCm(Loc) : 0.0, J});
			}
			AFGLightweightBuildableSubsystem* LW = bLightweight ? AFGLightweightBuildableSubsystem::Get(World) : nullptr;
			if (LW)
			{
				for (const auto& Kv : LW->GetAllLightweightBuildableInstances())
				{
					const FString Cls = Kv.Key ? Kv.Key->GetName() : FString();
					if (Cls.IsEmpty() || (!NameFilter.IsEmpty() && !Cls.Contains(NameFilter, ESearchCase::IgnoreCase)))
					{
						continue;
					}
					for (int32 i = 0; i < Kv.Value.Num(); ++i)
					{
						const FRuntimeBuildableInstanceData& D = Kv.Value[i];
						if (!D.BuiltWithRecipe)
						{
							continue;
						}
						const FVector Loc = D.Transform.GetTranslation();
						if (bNear && DistCm(Loc) > Radius * 100.0)
						{
							continue;
						}
						++Matches;
						TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
						J->SetStringField(TEXT("class"), Cls);
						J->SetNumberField(TEXT("x"), Loc.X / 100.0);
						J->SetNumberField(TEXT("y"), Loc.Y / 100.0);
						J->SetNumberField(TEXT("z"), Loc.Z / 100.0);
						J->SetNumberField(TEXT("yaw"), D.Transform.Rotator().Yaw);
						J->SetBoolField(TEXT("lightweight"), true);
						Found.Add({bNear ? DistCm(Loc) : 0.0, J});
					}
				}
			}
			if (bNear)
			{
				Found.StableSort([](const TPair<double, TSharedPtr<FJsonObject>>& A, const TPair<double, TSharedPtr<FJsonObject>>& B) { return A.Key < B.Key; });
			}
			TArray<TSharedPtr<FJsonValue>> Items;
			for (int32 i = 0; i < Found.Num() && i < Limit; ++i)
			{
				if (bNear)
				{
					Found[i].Value->SetNumberField(TEXT("distance_m"), Found[i].Key / 100.0);
				}
				Items.Add(MakeShared<FJsonValueObject>(Found[i].Value));
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalMatches"), Matches);
			Root->SetArrayField(TEXT("items"), Items);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolPlayerInventory()
	{
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &Result]()
		{
			APlayerController* PC = World->GetFirstPlayerController();
			AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
			if (!Char || !Char->GetInventory())
			{
				Result = TEXT("{\"error\":\"no player inventory\"}");
				return;
			}
			TArray<FInventoryStack> Stacks;
			Char->GetInventory()->GetInventoryStacks(Stacks, false);
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("usedSlots"), Stacks.Num());
			Root->SetArrayField(TEXT("items"), StacksToJson(Stacks));
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolListStorages(const TSharedPtr<FJsonObject>& Args)
	{
		int32 Limit = 25;
		Args->TryGetNumberField(TEXT("limit"), Limit);
		Limit = FMath::Clamp(Limit, 1, 200);
		bool bIncludeEmpty = false;
		Args->TryGetBoolField(TEXT("include_empty"), bIncludeEmpty);
		double NX = 0, NY = 0, NZ = 0;
		const bool bNear = Args->TryGetNumberField(TEXT("near_x"), NX) && Args->TryGetNumberField(TEXT("near_y"), NY);
		// Without a height the radius is flat, as in find_buildables.
		const bool bNearZ = bNear && Args->TryGetNumberField(TEXT("near_z"), NZ);
		double Radius = 200.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, Limit, bIncludeEmpty, bNear, bNearZ, NX, NY, NZ, Radius, &Result]()
		{
			const FVector Center(NX * 100.0, NY * 100.0, NZ * 100.0);
			struct FFound { AFGBuildableStorage* Storage; double Dist; TArray<FInventoryStack> Stacks; };
			TArray<FFound> Found;
			for (TActorIterator<AFGBuildableStorage> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				const FVector Loc = (*It)->GetActorLocation();
				const double Dist = !bNear ? 0.0 : (bNearZ ? FVector::Dist(Loc, Center) : FVector::Dist2D(Loc, Center));
				if (Dist > Radius * 100.0)
				{
					continue;
				}
				// The storage inventory specifically: a storage building also carries other
				// inventories (such as its power-shard slots), which are usually empty.
				TArray<FInventoryStack> Stacks;
				UFGInventoryComponent* Inv = (*It)->GetStorageInventory();
				if (Inv && IsValid(Inv) && Inv->IsValidLowLevelFast(true))
				{
					Inv->GetInventoryStacks(Stacks, false);
				}
				if (!bIncludeEmpty && Stacks.Num() == 0)
				{
					continue;
				}
				Found.Add({*It, Dist, MoveTemp(Stacks)});
			}
			if (bNear)
			{
				Found.Sort([](const FFound& A, const FFound& B) { return A.Dist < B.Dist; });
			}
			TArray<TSharedPtr<FJsonValue>> Items;
			for (const FFound& F : Found)
			{
				if (Items.Num() >= Limit)
				{
					break;
				}
				const TArray<FInventoryStack>& Stacks = F.Stacks;
				const FVector Loc = F.Storage->GetActorLocation();
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("class"), F.Storage->GetClass()->GetName());
				J->SetNumberField(TEXT("x"), Loc.X / 100.0);
				J->SetNumberField(TEXT("y"), Loc.Y / 100.0);
				J->SetNumberField(TEXT("z"), Loc.Z / 100.0);
				if (bNear)
				{
					J->SetNumberField(TEXT("distance_m"), F.Dist / 100.0);
				}
				J->SetArrayField(TEXT("items"), StacksToJson(Stacks));
				TMap<TSubclassOf<UFGItemDescriptor>, int32> Sums;
				for (const FInventoryStack& S : Stacks)
				{
					if (S.HasItems())
					{
						Sums.FindOrAdd(S.Item.GetItemClass()) += S.NumItems;
					}
				}
				TArray<FInventoryStack> TotalStacks;
				for (const TPair<TSubclassOf<UFGItemDescriptor>, int32>& Pair : Sums)
				{
					TotalStacks.Add(FInventoryStack(Pair.Value, Pair.Key));
				}
				J->SetArrayField(TEXT("totals"), StacksToJson(TotalStacks));
				Items.Add(MakeShared<FJsonValueObject>(J));
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalStorages"), Found.Num());
			Root->SetArrayField(TEXT("storages"), Items);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolSetRecipe(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0, Z = 0;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
		{
			return {true, TEXT("{\"error\":\"x,y,z (meters) required\"}")};
		}
		FString Product, RecipeName;
		Args->TryGetStringField(TEXT("product"), Product);
		Args->TryGetStringField(TEXT("recipe"), RecipeName);
		if (Product.IsEmpty() == RecipeName.IsEmpty())
		{
			return {true, TEXT("{\"error\":\"give one of product (an item name) or recipe (a recipe name, such as 'Alternate: Cast Screw' or 'Cast Screw')\"}")};
		}
		double Radius = 10.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, X, Y, Z, Radius, &Product, &RecipeName, &Result]()
		{
			const FVector C(X * 100.0, Y * 100.0, Z * 100.0);
			AFGBuildableFactory* Mach = nullptr;
			float Best = 1e30f;
			for (TActorIterator<AFGBuildableFactory> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				const float D = FVector::Dist((*It)->GetActorLocation(), C);
				if (D < Best) { Best = D; Mach = *It; }
			}
			if (!Mach || Best > Radius * 100.0)
			{
				Result = FString::Printf(TEXT("{\"error\":\"no factory within %.0f m\"}"), Radius);
				return;
			}
			AFGBuildableManufacturer* Manu = Cast<AFGBuildableManufacturer>(Mach);
			if (!Manu)
			{
				Result = FString::Printf(TEXT("{\"error\":\"nearest is not a manufacturer\",\"class\":\"%s\"}"), *Mach->GetClass()->GetName());
				return;
			}
			TArray<TSubclassOf<UFGRecipe>> Available;
			Manu->GetAvailableRecipes(Available);
			const FString AltPrefix = TEXT("alternate: ");
			auto NameOf = [](TSubclassOf<UFGRecipe> RC) { return UFGRecipe::GetRecipeName(RC).ToString(); };
			auto IsAlternate = [&AltPrefix, &NameOf](TSubclassOf<UFGRecipe> RC) { return LowerUnicode(NameOf(RC)).StartsWith(AltPrefix); };
			// The best match ranks lowest; a recipe that does not match at all is left out.
			auto Rank = [&](TSubclassOf<UFGRecipe> RC) -> int32
			{
				const FString RN = LowerUnicode(NameOf(RC));
				if (!RecipeName.IsEmpty())
				{
					const FString Want = LowerUnicode(RecipeName);
					const FString Bare = RN.StartsWith(AltPrefix) ? RN.Mid(AltPrefix.Len()) : RN;
					if (RN == Want) return 0;
					if (Bare == Want) return 1;
					return RN.Contains(Want) ? 2 : -1;
				}
				// By product: the item's exact name before a name that only contains it ("Wire" is
				// not "Quickwire"), and the standard recipe, named for its product, before an
				// alternate.
				const FString Want = LowerUnicode(Product);
				int32 Best = -1;
				for (const FItemAmount& P : UFGRecipe::GetProducts(RC))
				{
					const FString PN = LowerUnicode(ItemName(P.ItemClass));
					const int32 R = PN == Want ? 0 : (PN.Contains(Want) ? 3 : -1);
					if (R >= 0 && (Best < 0 || R < Best)) Best = R;
				}
				if (Best < 0) return -1;
				return Best + (RN == Want ? 0 : (IsAlternate(RC) ? 2 : 1));
			};
			TSubclassOf<UFGRecipe> Chosen = nullptr;
			int32 ChosenRank = -1;
			TArray<FString> Tied;
			for (TSubclassOf<UFGRecipe> RC : Available)
			{
				if (!RC) continue;
				const int32 R = Rank(RC);
				if (R < 0) continue;
				if (ChosenRank < 0 || R < ChosenRank)
				{
					Chosen = RC; ChosenRank = R; Tied.Reset();
				}
				if (R == ChosenRank) Tied.Add(NameOf(RC));
			}
			auto Quoted = [](const TArray<FString>& Names)
			{
				FString S;
				for (const FString& N : Names) { S += (S.IsEmpty() ? TEXT("\"") : TEXT(",\"")) + N.Replace(TEXT("\""), TEXT("'")) + TEXT("\""); }
				return S;
			};
			if (!Chosen)
			{
				TArray<FString> All;
				for (TSubclassOf<UFGRecipe> RC : Available)
				{
					if (RC) All.Add(NameOf(RC));
				}
				Result = FString::Printf(TEXT("{\"error\":\"no recipe of this machine matches\",\"recipes\":[%s]}"), *Quoted(All));
				return;
			}
			if (Tied.Num() > 1)
			{
				Result = FString::Printf(TEXT("{\"error\":\"more than one recipe matches equally\",\"matches\":[%s]}"), *Quoted(Tied));
				return;
			}
			// The game keeps the recipe of a machine that still holds parts, so they go to the
			// player first (or to a crate when the inventory is full), as its own recipe window does.
			const bool bChange = Manu->GetCurrentRecipe() != Chosen;
			if (bChange)
			{
				APlayerController* PC = World->GetFirstPlayerController();
				AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
				if (!Char)
				{
					Result = TEXT("{\"error\":\"no player to hand the machine's parts to\"}");
					return;
				}
				Manu->MoveOrDropInputInventory(Char);
				Manu->MoveOrDropOutputInventory(Char);
				Manu->SetRecipe(Chosen);
			}
			if (Manu->GetCurrentRecipe() != Chosen)
			{
				Result = FString::Printf(TEXT("{\"error\":\"the machine kept its recipe\",\"recipe\":\"%s\"}"),
					Manu->GetCurrentRecipe() ? *NameOf(Manu->GetCurrentRecipe()).Replace(TEXT("\""), TEXT("'")) : TEXT(""));
				return;
			}
			FString Products;
			for (const FItemAmount& P : UFGRecipe::GetProducts(Chosen))
			{
				Products += (Products.IsEmpty() ? TEXT("") : TEXT(", ")) + ItemName(P.ItemClass);
			}
			Result = FString::Printf(TEXT("{\"recipeSet\":true,\"changed\":%s,\"machine\":\"%s\",\"recipe\":\"%s\",\"recipeClass\":\"%s\",\"product\":\"%s\"}"),
				bChange ? TEXT("true") : TEXT("false"), *Mach->GetClass()->GetName(), *NameOf(Chosen).Replace(TEXT("\""), TEXT("'")), *Chosen->GetPathName(), *Products);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolGroundZ(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y))
		{
			return {true, TEXT("{\"error\":\"x,y (meters) required\"}")};
		}
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, X, Y, &Result]()
		{
			FHitResult Hit;
			const FVector Start(X * 100.0, Y * 100.0, 50000.0);
			const FVector End(X * 100.0, Y * 100.0, -50000.0);
			FCollisionQueryParams Q(SCENE_QUERY_STAT(McpGroundZ), false);
			if (World->LineTraceSingleByChannel(Hit, Start, End, ECC_WorldStatic, Q))
			{
				Result = FString::Printf(TEXT("{\"groundZ_m\":%.2f}"), Hit.ImpactPoint.Z / 100.0);
			}
			else
			{
				Result = TEXT("{\"groundZ_m\":null}");
			}
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolResourceNodes(const TSharedPtr<FJsonObject>& Args)
	{
		int32 Limit = 60;
		Args->TryGetNumberField(TEXT("limit"), Limit);
		Limit = FMath::Clamp(Limit, 1, 2000);
		double NX = 0, NY = 0, Radius = 0.0;
		bool bNear = Args->TryGetNumberField(TEXT("near_x"), NX) && Args->TryGetNumberField(TEXT("near_y"), NY);
		Args->TryGetNumberField(TEXT("radius_m"), Radius);
		FString ResFilter;
		Args->TryGetStringField(TEXT("resource"), ResFilter);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, Limit, bNear, NX, NY, Radius, &ResFilter, &Result]()
		{
			static const TCHAR* PurityNames[] = { TEXT("Impure"), TEXT("Normal"), TEXT("Pure") };
			TArray<TSharedPtr<FJsonValue>> Items;
			int32 Total = 0;
			const FString RF = LowerUnicode(ResFilter);
			for (TActorIterator<AFGResourceNode> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				const FVector LocPre = (*It)->GetActorLocation();
				if (bNear && Radius > 0.0) { const double ddx = LocPre.X / 100.0 - NX, ddy = LocPre.Y / 100.0 - NY; if (ddx*ddx + ddy*ddy > Radius*Radius) continue; }
				++Total;
				if (Items.Num() >= Limit)
				{
					continue;
				}
				const FString ResName = ItemName((*It)->GetResourceClass());
				if (!RF.IsEmpty() && !LowerUnicode(ResName).Contains(RF)) continue;
				const int32 Purity = (int32)(*It)->GetResourcePurity();
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("resource"), ItemName((*It)->GetResourceClass()));
				J->SetStringField(TEXT("purity"), Purity >= 0 && Purity < 3 ? PurityNames[Purity] : TEXT("Unknown"));
				const FVector Loc = (*It)->GetActorLocation();
				J->SetNumberField(TEXT("x"), Loc.X / 100.0);
				J->SetNumberField(TEXT("y"), Loc.Y / 100.0);
				J->SetNumberField(TEXT("z"), Loc.Z / 100.0);
				Items.Add(MakeShared<FJsonValueObject>(J));
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalNodes"), Total);
			Root->SetArrayField(TEXT("nodes"), Items);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolListRecipes(const TSharedPtr<FJsonObject>& Args)
	{
		FString Filter;
		Args->TryGetStringField(TEXT("item"), Filter);
		Filter = LowerUnicode(Filter);
		int32 Limit = 40;
		Args->TryGetNumberField(TEXT("limit"), Limit);
		Limit = FMath::Clamp(Limit, 1, 300);
		int32 Mode = 2; // 0=count only, 1=+product names, 2=full with ingredients
		Args->TryGetNumberField(TEXT("mode"), Mode);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &Filter, Limit, Mode, &Result]()
		{
			// NOTE: do NOT go through AFGGameState::GetRecipeManager() - its member layout
			// differs between our headers (CL491125) and the running game (CL513885).
			// Enumerate recipe classes directly instead (engine calls only, ABI-safe).
			auto AmountsToJson = [](const TArray<FItemAmount>& Amounts)
			{
				TArray<TSharedPtr<FJsonValue>> Arr;
				for (const FItemAmount& A : Amounts)
				{
					TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
					J->SetStringField(TEXT("item"), ItemName(A.ItemClass));
					J->SetNumberField(TEXT("count"), A.Amount);
					Arr.Add(MakeShared<FJsonValueObject>(J));
				}
				return Arr;
			};
			TArray<TSharedPtr<FJsonValue>> Items;
			int32 Matches = 0;
			UClass* RecipeBase = UFGRecipe::StaticClass();
			for (TObjectIterator<UClass> It; It; ++It)
			{
				UClass* RClass = *It;
				if (!RClass || !IsValid(RClass) || RClass->IsValidLowLevelFast(true) == false) continue;
				if (!RClass || RClass == RecipeBase || !RClass->IsChildOf(RecipeBase))
				{
					continue;
				}
				if (RClass->HasAnyClassFlags(EClassFlags::CLASS_Abstract | EClassFlags::CLASS_Deprecated))
				{
					continue;
				}
				const UFGRecipe* CDO = RClass->GetDefaultObject<UFGRecipe>();
				if (!CDO)
				{
					continue;
				}
				FString ProdNamesLower;
				const TArray<FItemAmount>* Products = nullptr;
				if (Mode >= 1)
				{
					Products = &CDO->GetProducts();
					for (const FItemAmount& P : *Products)
					{
						ProdNamesLower += LowerUnicode(ItemName(P.ItemClass)) + TEXT(";");
					}
					if (!Filter.IsEmpty() && !ProdNamesLower.Contains(Filter, ESearchCase::IgnoreCase))
					{
						continue;
					}
				}
				else
				{
					if (!Filter.IsEmpty())
					{
						continue; // filter requires names
					}
				}
				++Matches;
				if (Items.Num() >= Limit)
				{
					continue;
				}
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("recipe"), RClass ? RClass->GetName() : TEXT("?"));
				if (Mode >= 1 && Products)
				{
					J->SetArrayField(TEXT("products"), AmountsToJson(*Products));
					// Mark buildable recipes: product descriptor carries a hologram class,
					// so the build/build_belt tools can drive it through the game pipeline.
					for (const FItemAmount& P : *Products)
					{
						UClass* PCls = P.ItemClass;
						if (PCls && PCls->IsChildOf(UFGBuildDescriptor::StaticClass()))
						{
							UClass* HC = UFGBuildDescriptor::GetHologramClass(TSubclassOf<UFGBuildDescriptor>(PCls));
							if (HC)
							{
								J->SetBoolField(TEXT("buildable"), true);
								J->SetStringField(TEXT("hologram"), HC->GetName());
								break;
							}
						}
					}
				}
				if (Mode >= 2)
				{
					J->SetArrayField(TEXT("ingredients"), AmountsToJson(CDO->GetIngredients()));
				}
				Items.Add(MakeShared<FJsonValueObject>(J));
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalRecipes"), Matches);
			Root->SetArrayField(TEXT("items"), Items);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	UClass* FindClassByPattern(UClass* Base, const FString& Pattern, TArray<FString>& OutNearMatches)
	{
		const FString P = LowerUnicode(Pattern);
		UClass* Best = nullptr;
		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* C = *It;
			if (!C || !IsValid(C) || C->IsValidLowLevelFast(true) == false) continue;
			if (!C || C == Base || !C->IsChildOf(Base))
			{
				continue;
			}
			if (C->HasAnyClassFlags(EClassFlags::CLASS_Abstract | EClassFlags::CLASS_Deprecated))
			{
				continue;
			}
			const FString CName = LowerUnicode(C->GetName());
			if (CName == P)
			{
				return C; // exact class name wins immediately
			}
			if (CName.Contains(P))
			{
				if (!Best)
				{
					Best = C;
				}
				if (OutNearMatches.Num() < 8)
				{
					OutNearMatches.Add(C->GetName());
				}
			}
		}
		return Best;
	}

	TSubclassOf<UFGItemDescriptor> FindItemDescriptor(const FString& Query, TArray<FString>& OutNearMatches)
	{
		const FString Q = LowerUnicode(Query);
		UClass* Exact = nullptr;
		UClass* Partial = nullptr;
		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* C = *It;
			if (!C || !IsValid(C) || C->IsValidLowLevelFast(true) == false) continue;
			if (!C || !C->IsChildOf(UFGItemDescriptor::StaticClass()))
			{
				continue;
			}
			if (C->HasAnyClassFlags(EClassFlags::CLASS_Abstract))
			{
				continue;
			}
			const FString Disp = LowerUnicode(UFGItemDescriptor::GetItemName(C).ToString());
			const FString CName = LowerUnicode(C->GetName());
			if (Disp == Q || CName == Q)
			{
				Exact = C;
				break;
			}
			if (!Partial && (Disp.Contains(Q) || CName.Contains(Q)))
			{
				Partial = C;
			}
			if ((Disp.Contains(Q) || CName.Contains(Q)) && OutNearMatches.Num() < 8)
			{
				OutNearMatches.Add(UFGItemDescriptor::GetItemName(C).ToString());
			}
		}
		return (Exact ? Exact : Partial);
	}

	// Candidate names as a JSON array of strings.
	FString NearJson(const TArray<FString>& Near)
	{
		FString Out = TEXT("[");
		for (int32 i = 0; i < Near.Num(); ++i)
		{
			Out += FString::Printf(TEXT("%s\"%s\""), i ? TEXT(",") : TEXT(""), *Near[i].Replace(TEXT("\\"), TEXT("\\\\")).Replace(TEXT("\""), TEXT("\\\"")));
		}
		return Out + TEXT("]");
	}

	FMcpToolResult ToolGiveItem(const TSharedPtr<FJsonObject>& Args)
	{
		FString ItemQuery;
		if (!Args->TryGetStringField(TEXT("item"), ItemQuery) || ItemQuery.IsEmpty())
		{
			return {true, TEXT("{\"error\":\"item (display name or class) required\"}")};
		}
		int32 Count = 1;
		Args->TryGetNumberField(TEXT("count"), Count);
		if (Count < 0) { Count = FMath::Clamp(Count, -10000, -1); }
		else { Count = FMath::Clamp(Count, 1, 10000); }
		double NX = 0, NY = 0, NZ = 0;
		const bool bStorage = Args->TryGetNumberField(TEXT("storage_x"), NX)
			&& Args->TryGetNumberField(TEXT("storage_y"), NY)
			&& Args->TryGetNumberField(TEXT("storage_z"), NZ);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &ItemQuery, Count, bStorage, NX, NY, NZ, &Result]()
		{
			TArray<FString> Near;
			TSubclassOf<UFGItemDescriptor> Desc = FindItemDescriptor(ItemQuery, Near);
			if (!Desc)
			{
				Result = FString::Printf(TEXT("{\"error\":\"item not found\",\"nearMatches\":%s}"), *NearJson(Near));
				return;
			}
			UFGInventoryComponent* TargetInv = nullptr;
			float BestDist = TNumericLimits<float>::Max();
			auto PropInv=[&](AActor* A,const TCHAR* Name)->UFGInventoryComponent*
			{
				for (TFieldIterator<FObjectProperty> Pit(A->GetClass()); Pit; ++Pit)
				{
					if (FCString::Stricmp(*Pit->GetName(), Name) == 0)
					{
						UObject* V = Pit->GetObjectPropertyValue(A);
						return Cast<UFGInventoryComponent>(V);
					}
				}
				return nullptr;
			};
			if (bStorage)
			{
				const FVector Center(NX * 100.0, NY * 100.0, NZ * 100.0);
				// the nearest of the fuel generators within 15 m and the storages at any distance
				for (TActorIterator<AFGBuildableGeneratorFuel> It(World); It; ++It)
				{
					if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
					const float D = FVector::Dist((*It)->GetActorLocation(), Center);
					if (D < 1500.f && D < BestDist)
					{
						UFGInventoryComponent* FuelInv = (*It)->GetFuelInventory();
						if (!FuelInv) FuelInv = PropInv(*It, TEXT("mFuelInventory"));
						if (!FuelInv)
						{
							TArray<UFGInventoryComponent*> Invs;
							(*It)->GetComponents<UFGInventoryComponent>(Invs);
							for (UFGInventoryComponent* I : Invs)
							{
								if (I) { FuelInv = I; break; }
							}
						}
						if (FuelInv)
						{
							BestDist = D;
							TargetInv = FuelInv;
						}
					}
				}
			}
			if (bStorage)
			{
				{
					const FVector Center(NX * 100.0, NY * 100.0, NZ * 100.0);
					for (TActorIterator<AFGBuildableStorage> It(World); It; ++It)
					{
						if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
						const float D = FVector::Dist((*It)->GetActorLocation(), Center);
						UFGInventoryComponent* SI = (*It)->GetStorageInventory();
						if (!SI) SI = PropInv(*It, TEXT("mInventory"));
						if (D < BestDist && SI)
						{
							BestDist = D;
							TargetInv = SI;
						}
					}
					if (!TargetInv)
					{
						// generators: fill the fuel inventory when pointing at one
						for (TActorIterator<AFGBuildableGeneratorFuel> It(World); It; ++It)
						{
							if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
							const float D = FVector::Dist((*It)->GetActorLocation(), Center);
							if (D < 3000.f && (*It)->GetFuelInventory())
							{
								TargetInv = (*It)->GetFuelInventory();
								break;
							}
						}
					}
					if (!TargetInv)
					{
						APlayerController* PC0 = World->GetFirstPlayerController();
						AFGCharacterPlayer* Ch0 = PC0 ? Cast<AFGCharacterPlayer>(PC0->GetPawn()) : nullptr;
						if (Ch0) TargetInv = Ch0->GetInventory(); // fell back to player inventory, caller can move it via UI/belt
					}
				}
			}
			else
			{
				APlayerController* PC = World->GetFirstPlayerController();
				AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
				TargetInv = Char ? Char->GetInventory() : nullptr;
			}
			if (!TargetInv)
			{
				Result = TEXT("{\"error\":\"no target inventory\"}");
				return;
			}
			const FInventoryItem Item(Desc);
			if (Count < 0)
			{
				const int32 Want = -Count;
				const int32 Have = TargetInv->GetNumItems(Desc);
				const int32 Rem = FMath::Min(Want, Have);
				if (Rem > 0) { TargetInv->Remove(Desc, Rem); }
				Result = FString::Printf(TEXT("{\"item\":\"%s\",\"removed\":%d,\"requested\":%d}"), *UFGItemDescriptor::GetItemName(Desc).ToString(), Rem, Want);
			}
			else
			{
				int32 Added = 0;
				for (int32 i = 0; i < Count; ++i)
				{
					if (!TargetInv->AddItem(Item))
					{
						break;
					}
					++Added;
				}
				const AActor* Tgt = TargetInv->GetOwner();
				const FString TgtCls = Tgt ? Tgt->GetClass()->GetName() : TEXT("?");
				int32 DbgGen = 0, DbgSto = 0;
				FString DbgInv;
				AFGBuildableGeneratorFuel* NearGen = nullptr;
				float NearD = TNumericLimits<float>::Max();
				for (TActorIterator<AFGBuildableGeneratorFuel> It(World); It; ++It) { ++DbgGen; const float D = FVector::Dist((*It)->GetActorLocation(), FVector(NX*100.0,NY*100.0,NZ*100.0)); if (D < NearD) { NearD = D; NearGen = *It; } }
				for (TActorIterator<AFGBuildableStorage> It(World); It; ++It) { ++DbgSto; }
				if (NearGen)
				{
					TArray<UFGInventoryComponent*> Invs;
					NearGen->GetComponents<UFGInventoryComponent>(Invs);
					DbgInv = FString::Printf(TEXT("neargen=%s d=%.1f comps=%d"), *NearGen->GetClass()->GetName(), NearD / 100.0, Invs.Num());
					for (UFGInventoryComponent* I : Invs) DbgInv += FString::Printf(TEXT("|%s"), *GetNameSafe(I));
				}
				Result = FString::Printf(TEXT("{\"item\":\"%s\",\"added\":%d,\"requested\":%d,\"target\":\"%s\",\"bStorage\":%s,\"gens\":%d,\"stor\":%d,\"dbg\":\"%s\"}"), *UFGItemDescriptor::GetItemName(Desc).ToString(), Added, Count, *TgtCls, bStorage ? TEXT("true") : TEXT("false"), DbgGen, DbgSto, *DbgInv);
			}
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	// =====================================================================
	// Hologram build pipeline - everything is built exactly like the player
	// does it with the build gun: spawn hologram from recipe, feed it hit
	// results (placement/snap/ground logic runs inside game code), step
	// multi-step placement ("clicks"), validate through the game's own
	// rules and finally Construct() - which spawns the real buildable(s)
	// with proper spline geometry, connector snapping, power linking and
	// child support poles.
	// =====================================================================

	FHitResult MakePointHit(const FVector& Pos, AActor* TargetActor, const FVector& Normal)
	{
		// This engine build's FHitResult identifies the hit actor via HitObjectHandle
		// (FActorInstanceHandle); there is no Actor/bStartInside/TraceTag member.
		FHitResult Hit;
		Hit.Init(Pos, Pos);
		Hit.bBlockingHit = true;
		Hit.Time = 0.f;
		Hit.Distance = 0.f;
		Hit.Location = Pos;
		Hit.ImpactPoint = Pos;
		Hit.Normal = Normal.GetSafeNormal();
		Hit.ImpactNormal = Hit.Normal;
		if (TargetActor)
		{
			Hit.HitObjectHandle = FActorInstanceHandle(TargetActor);
		}
		return Hit;
	}

	// Turns a placed hologram to face WantYaw (degrees). The scroll-rotate value is an offset
	// from wherever placement puts the hologram, and its unit differs between hologram types
	// (degrees for most, rotation steps for some), so the base facing is measured with the
	// offset at 0 and each candidate value is checked against the facing it produces.
	// Returns the yaw the hologram ends up with.
	float AlignHologramYaw(AFGHologram* H, const FHitResult& Hit, float WantYaw)
	{
		const FVector WantFwd(FMath::Cos(FMath::DegreesToRadians(WantYaw)), FMath::Sin(FMath::DegreesToRadians(WantYaw)), 0.f);
		auto Facing = [H]()
		{
			FVector F = H->GetActorForwardVector();
			F.Z = 0.f;
			return F.GetSafeNormal();
		};
		H->SetScrollRotateValue(0);
		H->UpdateHologramPlacement(Hit);
		const FVector BaseFwd = Facing();
		if (BaseFwd.IsNearlyZero())
		{
			return H->GetActorRotation().Yaw;
		}
		const float BaseYaw = FMath::RadiansToDegrees(FMath::Atan2(BaseFwd.Y, BaseFwd.X));
		const float Delta = FMath::FindDeltaAngleDegrees(BaseYaw, WantYaw);
		const int32 Step = FMath::Max(1, H->GetRotationStep());
		const int32 Candidates[] = {
			FMath::RoundToInt(Delta),
			FMath::RoundToInt(-Delta),
			FMath::RoundToInt(Delta / Step),
			FMath::RoundToInt(-Delta / Step),
		};
		int32 Best = 0;
		float BestDot = FVector::DotProduct(BaseFwd, WantFwd);
		for (const int32 Value : Candidates)
		{
			H->SetScrollRotateValue(Value);
			H->UpdateHologramPlacement(Hit);
			const float Dot = FVector::DotProduct(Facing(), WantFwd);
			if (Dot > BestDot)
			{
				BestDot = Dot;
				Best = Value;
			}
			if (Dot >= 0.9995f)
			{
				break;
			}
		}
		H->SetScrollRotateValue(Best);
		H->UpdateHologramPlacement(Hit);
		return H->GetActorRotation().Yaw;
	}

	// Resolve a user query ("smelter", "Conveyor Belt Mk1", "Build_SmelterMk1"...) to a
	// recipe whose product is a build descriptor with a hologram class.
	// A name reduced to its lowercase letters and digits: "Conveyor Belt Mk.1" and
	// "conveyor belt mk1" compare equal.
	FString NameKey(const FString& Name)
	{
		FString Key;
		for (const TCHAR C : LowerUnicode(Name))
		{
			if (FChar::IsAlnum(C) || C > 127)
			{
				Key.AppendChar(C);
			}
		}
		return Key;
	}

	bool ResolveBuildRecipe(const FString& Query, TSubclassOf<UFGRecipe>& OutRecipe, FString& OutProduct, TArray<FString>& Near)
	{
		const FString Q = LowerUnicode(Query);
		const FString QKey = NameKey(Query);
		int32 PartialLen = TNumericLimits<int32>::Max();
		UClass* RecipeBase = UFGRecipe::StaticClass();
		TSubclassOf<UFGRecipe> Partial = nullptr;
		TSubclassOf<UFGRecipe> Integrated = nullptr;
		TSet<FString> AllNames;
		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* RClass = *It;
			if (!RClass || !IsValid(RClass) || RClass->IsValidLowLevelFast(true) == false) continue;
			if (!RClass || RClass == RecipeBase || !RClass->IsChildOf(RecipeBase)) continue;
			if (RClass->HasAnyClassFlags(EClassFlags::CLASS_Abstract | EClassFlags::CLASS_Deprecated)) continue;
			const UFGRecipe* CDO = RClass->GetDefaultObject<UFGRecipe>();
			if (!CDO) continue;
			for (const FItemAmount& P : CDO->GetProducts())
			{
				UClass* PCls = P.ItemClass;
				if (!PCls || !PCls->IsChildOf(UFGBuildDescriptor::StaticClass())) continue;
				if (!UFGBuildDescriptor::GetHologramClass(TSubclassOf<UFGBuildDescriptor>(PCls))) continue;
				const FString Disp = LowerUnicode(UFGItemDescriptor::GetItemName(PCls).ToString());
				const FString CName = LowerUnicode(PCls->GetName());
				UClass* BuildableCls = PCls->IsChildOf(UFGBuildingDescriptor::StaticClass())
					? UFGBuildingDescriptor::GetBuildableClass(TSubclassOf<UFGBuildingDescriptor>(PCls)).Get() : nullptr;
				const FString BKey = BuildableCls ? NameKey(BuildableCls->GetName()) : FString();
				AllNames.Add(UFGItemDescriptor::GetItemName(PCls).ToString());
				if (Disp == Q || CName == Q || (!QKey.IsEmpty() && (NameKey(Disp) == QKey || NameKey(CName) == QKey || BKey == QKey)))
				{
					// Built-in parts of other buildings (the HUB's biomass burner) share display names
					// with the real build-menu buildings; those answer only when nothing else matches.
					if (CName.Contains(TEXT("integrated")))
					{
						if (!Integrated) Integrated = RClass;
						continue;
					}
					OutRecipe = RClass;
					OutProduct = UFGItemDescriptor::GetItemName(PCls).ToString();
					return true;
				}
				if (Disp.Contains(Q) || CName.Contains(Q) || (!QKey.IsEmpty() && (NameKey(Disp).Contains(QKey) || BKey.Contains(QKey))))
				{
					if (Disp.Len() < PartialLen)
					{
						Partial = RClass;
						PartialLen = Disp.Len();
					}
					if (Near.Num() < 12) Near.Add(UFGItemDescriptor::GetItemName(PCls).ToString());
				}
			}
		}
		if (Integrated)
		{
			OutRecipe = Integrated;
			const UFGRecipe* ICDO = Integrated->GetDefaultObject<UFGRecipe>();
			OutProduct = (ICDO && !ICDO->GetProducts().IsEmpty()) ? ItemName(ICDO->GetProducts()[0].ItemClass) : FString();
			return true;
		}
		if (Partial)
		{
			OutRecipe = Partial;
			const UFGRecipe* CDO = Partial->GetDefaultObject<UFGRecipe>();
			OutProduct = (CDO && !CDO->GetProducts().IsEmpty()) ? ItemName(CDO->GetProducts()[0].ItemClass) : FString();
			return true;
		}
		if (Near.Num() == 0)
		{
			TArray<FString> Words;
			FString Word;
			for (const TCHAR C : Q + TEXT(" "))
			{
				if (FChar::IsAlnum(C) || C > 127)
				{
					Word.AppendChar(C);
				}
				else if (!Word.IsEmpty())
				{
					Words.Add(Word);
					Word.Reset();
				}
			}
			TArray<TPair<int32, FString>> Scored;
			for (const FString& Name : AllNames)
			{
				const FString Lower = LowerUnicode(Name);
				int32 Score = 0;
				for (const FString& W : Words)
				{
					Score += Lower.Contains(W) ? 1 : 0;
				}
				if (Score > 0)
				{
					Scored.Add({Score, Name});
				}
			}
			Scored.Sort([](const TPair<int32, FString>& A, const TPair<int32, FString>& B) { return A.Key != B.Key ? A.Key > B.Key : A.Value.Len() < B.Value.Len(); });
			for (int32 i = 0; i < Scored.Num() && i < 12; ++i)
			{
				Near.Add(Scored[i].Value);
			}
		}
		return false;
	}

	FString HoloDisqualifierText(AFGHologram* H)
	{
		TArray<TSubclassOf<UFGConstructDisqualifier>> Disqs;
		H->GetConstructDisqualifiers(Disqs);
		FString Out;
		for (TSubclassOf<UFGConstructDisqualifier> D : Disqs)
		{
			if (!D) continue;
			const FString Name = D->GetName();
			const FString Text = UFGConstructDisqualifier::GetDisqualifyingText(D).ToString();
			if (!Out.IsEmpty()) Out += TEXT("; ");
			Out += Name + (Text.IsEmpty() ? FString() : FString::Printf(TEXT(" (%s)"), *Text));
		}
		return Out;
	}

	// What `force` places past: the refusals a piece gets for clipping through rock, terrain or
	// other buildings (clearance, floor, aim, placement), and the hologram's own initializing and
	// soft warnings. Cost, players, creatures, vehicles, snapping and a line's shape still refuse.
	bool IsForceableReason(TSubclassOf<UFGConstructDisqualifier> D)
	{
		if (!D)
		{
			return false;
		}
		if (UFGConstructDisqualifier::GetIsSoftDisqualifier(D))
		{
			return true;
		}
		static const TCHAR* Clipping[] = {
			TEXT("FGCDInitializing"), TEXT("FGCDInvalidAimLocation"), TEXT("FGCDInvalidPlacement"),
			TEXT("FGCDEncroachingClearance"), TEXT("FGCDEncroachingSoftClearance"), TEXT("FGCDInvalidFloor"),
		};
		const FString Name = D->GetName();
		for (const TCHAR* C : Clipping)
		{
			if (Name.Equals(C))
			{
				return true;
			}
		}
		return false;
	}

	// For `force`: when every reason the hologram and each child it shows give against placing
	// them is forceable, clears them all, adds their names to Forced and returns true.
	bool ForcePast(AFGHologram* H, TArray<FString>& Forced)
	{
		TArray<AFGHologram*> All{H};
		for (AFGHologram* Child : H->GetHologramChildren())
		{
			if (Child && IsValid(Child))
			{
				All.Add(Child);
			}
		}
		TArray<FString> Names;
		for (AFGHologram* Ho : All)
		{
			TArray<TSubclassOf<UFGConstructDisqualifier>> Dq;
			Ho->GetConstructDisqualifiers(Dq);
			for (TSubclassOf<UFGConstructDisqualifier> D : Dq)
			{
				if (!IsForceableReason(D))
				{
					return false;
				}
				Names.AddUnique(D->GetName());
			}
		}
		for (AFGHologram* Ho : All)
		{
			Ho->ResetConstructDisqualifiers();
			Ho->SetPlacementMaterialState(EHologramMaterialState::HMS_OK);
		}
		for (const FString& N : Names)
		{
			if (N != TEXT("FGCDInitializing"))
			{
				Forced.AddUnique(N);
			}
		}
		return true;
	}

	FString ForcedJson(const TArray<FString>& Forced)
	{
		return Forced.Num() ? FString::Printf(TEXT(",\"forced\":\"%s\""), *FString::Join(Forced, TEXT("; "))) : FString();
	}

	// Validate + construct + reconcile build cost against the player inventory.
	// Destroys the hologram on every path. Returns a JSON result string. bForce places past the
	// refusals ForcePast clears, and the reply's "forced" names them.
	FString FinishHoloBuild(AFGHologram* H, UWorld* World, const FString& Label, bool bDryRun = false, bool bForce = false)
	{
		TArray<FString> Forced;
		if (!H) return FString::Printf(TEXT("{\"error\":\"%s: hologram spawn failed\"}"), *Label);

		APlayerController* PC = World->GetFirstPlayerController();
		AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
		UFGInventoryComponent* Inv = Char ? Char->GetInventory() : nullptr;

		// The game keeps FGCDInitializing on the disqualifier list until the hologram
		// has ticked a few times after spawn. We run synchronously on the game thread,
		// so pump the hologram's own Tick() (public virtual, exported) to fast-forward
		// that initialization instead of waiting for real frames.
		for (int32 t = 0; t < 60; ++t)
		{
			H->ValidatePlacementAndCost(Inv);
			if (H->CanConstruct()) break;
			TArray<TSubclassOf<UFGConstructDisqualifier>> DqNow;
			H->GetConstructDisqualifiers(DqNow);
			bool bInitializing = false;
			for (TSubclassOf<UFGConstructDisqualifier> D : DqNow)
			{
				if (D && (LowerUnicode(D->GetName()).Contains(TEXT("initializing")) || UFGConstructDisqualifier::GetIsSoftDisqualifier(D)))
				{
					bInitializing = true;
					break;
				}
			}
			if (!bInitializing) break;
			if (!H->HasActorBegunPlay())
			{
				H->DispatchBeginPlay();
			}
			H->Tick(0.05f);
		}

		H->ValidatePlacementAndCost(Inv);
		if (bDryRun)
		{
			const FString Dq = HoloDisqualifierText(H);
			// Mirror the real path: init/soft disqualifiers do not block construction.
			bool bValid = H->CanConstruct();
			if (!bValid)
			{
				TArray<TSubclassOf<UFGConstructDisqualifier>> DqDry;
				H->GetConstructDisqualifiers(DqDry);
				bValid = DqDry.Num() > 0;
				for (TSubclassOf<UFGConstructDisqualifier> D : DqDry)
				{
					if (!D || !(LowerUnicode(D->GetName()).Contains(TEXT("initializing")) || UFGConstructDisqualifier::GetIsSoftDisqualifier(D)))
					{
						bValid = false;
						break;
					}
				}
			}
			if (!bValid && bForce)
			{
				bValid = ForcePast(H, Forced);
			}
			const FVector HL = H->GetActorLocation();
			H->Destroy();
			return FString::Printf(TEXT("{\"dryRun\":true,\"valid\":%s,\"reasons\":\"%s\",\"at\":{\"x\":%.2f,\"y\":%.2f,\"z\":%.2f}%s}"),
				bValid ? TEXT("true") : TEXT("false"), *Dq, HL.X / 100.0, HL.Y / 100.0, HL.Z / 100.0, *ForcedJson(Forced));
		}
		if (!H->CanConstruct())
		{
			// FGCDInitializing is UI noise: Construct() succeeds without it cleared
			// (verified live). Soft disqualifiers (yellow clearance warnings) are
			// buildable in vanilla too. Only when EVERY remaining reason is init/soft
			// do we reset the list and construct; genuine hard rejections still fail.
			TArray<TSubclassOf<UFGConstructDisqualifier>> DqSoft;
			H->GetConstructDisqualifiers(DqSoft);
			bool bOnlyInit = DqSoft.Num() > 0;
			for (TSubclassOf<UFGConstructDisqualifier> D : DqSoft)
			{
				if (!D || !(LowerUnicode(D->GetName()).Contains(TEXT("initializing")) || UFGConstructDisqualifier::GetIsSoftDisqualifier(D)))
				{
					bOnlyInit = false;
					break;
				}
			}
			if (bOnlyInit)
			{
				H->ResetConstructDisqualifiers();
				H->SetPlacementMaterialState(EHologramMaterialState::HMS_OK);
			}
			else if (!(bForce && ForcePast(H, Forced)))
			{
				const FString Dq = HoloDisqualifierText(H);
				H->Destroy();
				return FString::Printf(TEXT("{\"error\":\"placement rejected by game rules\",\"holoClass\":\"%s\",\"reasons\":\"%s\"}"),
					*H->GetClass()->GetName(), *Dq);
			}
		}

		// Snapshot cost items before Construct so we can tell whether the game
		// itself deducted them; deduct only any shortfall ourselves afterwards.
		const TArray<FItemAmount> Cost = H->GetCost(true);
		TMap<UClass*, int32> BeforeByClass;
		if (Inv)
		{
			for (const FItemAmount& C : Cost)
			{
				UClass* IC = C.ItemClass;
				if (IC && !BeforeByClass.Contains(IC)) BeforeByClass.Add(IC, Inv->GetNumItems(C.ItemClass));
			}
		}

		TArray<AActor*> Children;
		AActor* Built = nullptr;
		UWorld* BuildWorld = H->GetWorld();
		const FVector HoloPos = H->GetActorLocation();
		auto DoConstructOnce = [&](void) -> AActor*
		{
			// A default FNetConstructionID{-1,0,0} never gets its construction ACK,
			// which can leave spawned buildables in limbo (ghost builds: Construct
			// returns an actor that vanishes right after). Mint a real id like the
			// game's build gun does.
			FNetConstructionID NetID;
			if (AFGBuildableSubsystem* Sub = AFGBuildableSubsystem::Get(H))
				NetID = Sub->GetNewNetConstructionID();
			TArray<AActor*> Kids;
			AActor* B = nullptr;
			if (AFGBuildableHologram* BH = Cast<AFGBuildableHologram>(H))
				B = BH->Construct(Kids, NetID);
			else
				B = H->Construct(Kids, NetID);
			Children.Append(Kids);
			return B;
		};
		auto SeenInWorld = [&](void) -> bool
		{
			for (TActorIterator<AFGBuildable> It(BuildWorld); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				const AFGBuildable* B = *It;
 if (!B || !IsValid(B) || B->IsValidLowLevelFast(true) == false) continue;
				if (IsValid(B) && FVector::DistSquared2D(B->GetActorLocation(), HoloPos) < 900.f)
					return true;
			}
			// Lightweight classes (foundations, walls...) are stored as instances
			// in the subsystem - no actor is left behind on purpose. Check there too.
			if (AFGLightweightBuildableSubsystem* LW = AFGLightweightBuildableSubsystem::Get(BuildWorld))
			{
				for (const auto& Kv : LW->GetAllLightweightBuildableInstances())
				{
					for (const FRuntimeBuildableInstanceData& D : Kv.Value)
					{
						if (!D.BuiltWithRecipe) continue;
						if (FVector::DistSquared2D(D.Transform.GetTranslation(), HoloPos) < 900.f)
							return true;
					}
				}
			}
			return false;
		};
		Built = DoConstructOnce();
		bool bSeen = SeenInWorld();
		if (!bSeen)
		{
			// ghost retry: construct once more with a fresh net id
			Built = DoConstructOnce();
			bSeen = SeenInWorld();
		}
		const bool bVerified = bSeen || (Built && IsValid(Built));
		H->Destroy();

		if (!bVerified)
		{
			FString Dbg = TEXT("null");
			int32 TotalBuildables = 0;
			for (TActorIterator<AFGBuildable> It(BuildWorld); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				++TotalBuildables;
			}
			if (Built && IsValid(Built))
			{
				const FVector BL = Built->GetActorLocation();
				Dbg = FString::Printf(TEXT("loc=%.1f,%.1f,%.1f root=%d begun=%d"),
					BL.X / 100.0, BL.Y / 100.0, BL.Z / 100.0,
					Built->GetRootComponent() ? 1 : 0, Built->HasActorBegunPlay() ? 1 : 0);
			}
			return FString::Printf(TEXT("{\"error\":\"%s: construct produced no registered actor (ghost)\",\"gotClass\":\"%s\",\"builtInfo\":\"%s\",\"worldBuildables\":%d}"),
				*Label, Built ? *Built->GetClass()->GetName() : TEXT("null"), *Dbg, TotalBuildables);
		}

		int32 Deducted = 0;
		if (Inv)
		{
			for (const FItemAmount& C : Cost)
			{
				UClass* IC = C.ItemClass;
				if (!IC) continue;
				const int32 Before = BeforeByClass.Contains(IC) ? BeforeByClass[IC] : Inv->GetNumItems(C.ItemClass);
				const int32 Now = Inv->GetNumItems(C.ItemClass);
				const int32 Removed = Before - Now;
				if (Removed < C.Amount)
				{
					Inv->Remove(C.ItemClass, C.Amount - Removed);
					Deducted += C.Amount - Removed;
				}
			}
		}

		const bool bHasBuilt = Built && IsValid(Built);
		const FVector Loc = bHasBuilt ? Built->GetActorLocation() : HoloPos;
		const FString Cls = bHasBuilt ? Built->GetClass()->GetName() : TEXT("lightweight-instance");
		return FString::Printf(TEXT("{\"built\":\"%s\",\"at\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f},\"yaw\":%.0f,\"children\":%d,\"extraCostDeducted\":%d%s}"),
			*Cls, Loc.X / 100.0, Loc.Y / 100.0, Loc.Z / 100.0,
			bHasBuilt ? Built->GetActorRotation().Yaw : 0.f, Children.Num(), Deducted, *ForcedJson(Forced));
	}

	FMcpToolResult ToolBuild(const TSharedPtr<FJsonObject>& Args)
	{
		FString Query;
		FString BlueprintName;
		Args->TryGetStringField(TEXT("blueprint"), BlueprintName);
		if ((!Args->TryGetStringField(TEXT("query"), Query) || Query.IsEmpty()) && BlueprintName.IsEmpty())
		{
			return {true, TEXT("{\"error\":\"query (product display name or class, e.g. 'Smelter' / 'Foundation') or blueprint (a saved blueprint's name) required\"}")};
		}
		double X = 0, Y = 0, Z = 0, Yaw = 0;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
		{
			return {true, TEXT("{\"error\":\"arguments x,y,z (meters) required\"}")};
		}
		const bool bHasYaw = Args->TryGetNumberField(TEXT("yaw"), Yaw);
		FString BuildMode;
		Args->TryGetStringField(TEXT("build_mode"), BuildMode);
		// zoop: extra pieces along the hologram's own forward (x), right (y) and up (z) axes.
		FIntVector Zoop(0, 0, 0);
		bool bZoop = false;
		const TSharedPtr<FJsonObject>* ZoopObj = nullptr;
		if (Args->TryGetObjectField(TEXT("zoop"), ZoopObj) && ZoopObj)
		{
			double ZX = 0, ZY = 0, ZZ = 0;
			(*ZoopObj)->TryGetNumberField(TEXT("x"), ZX);
			(*ZoopObj)->TryGetNumberField(TEXT("y"), ZY);
			(*ZoopObj)->TryGetNumberField(TEXT("z"), ZZ);
			Zoop = FIntVector((int32)ZX, (int32)ZY, (int32)ZZ);
			bZoop = Zoop != FIntVector::ZeroValue;
		}
		double FlatZ = 0;
		const bool bFlat = Args->TryGetNumberField(TEXT("flat_z"), FlatZ);
		bool DryRun = false;
		Args->TryGetBoolField(TEXT("dry_run"), DryRun);
		const bool bDry = DryRun;
		bool bForce = false;
		Args->TryGetBoolField(TEXT("force"), bForce);
		// grid: snap x,y to world-grid cell centers (cell size g, centers at k*g + g/2,
		// which is exactly how the game's 8m foundation grid sits around world origin).
		double Grid = 0;
		Args->TryGetNumberField(TEXT("grid"), Grid);
		if (Grid > 0.0)
		{
			const double G = Grid * 100.0;
			X = (FMath::FloorToDouble(X * 100.0 / G) * G + G * 0.5) / 100.0;
			Y = (FMath::FloorToDouble(Y * 100.0 / G) * G + G * 0.5) / 100.0;
		}

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &Query, &BlueprintName, &BuildMode, Zoop, bZoop, X, Y, Z, Yaw, bHasYaw, bFlat, FlatZ, bDry, DryRun, bForce, &Result]()
		{
			TSubclassOf<UFGRecipe> Recipe = nullptr;
			FString ProductName;
			TArray<FString> Near;
			// A saved blueprint is placed as the build gun places one: the session's blueprint
			// descriptor is made the active one, then the game's shared blueprint recipe is built.
			UFGBlueprintDescriptor* BlueprintDesc = nullptr;
			if (!BlueprintName.IsEmpty())
			{
				AFGBlueprintSubsystem* Blueprints = AFGBlueprintSubsystem::Get(World);
				BlueprintDesc = Blueprints ? Blueprints->GetBlueprintDescriptorByNameString(BlueprintName) : nullptr;
				if (!BlueprintDesc)
				{
					TArray<UFGBlueprintDescriptor*> All;
					AFGBlueprintSubsystem::GetBlueprintDescriptors(All, World);
					const FString Key = NameKey(BlueprintName);
					for (UFGBlueprintDescriptor* D : All)
					{
						if (D && Near.Num() < 12 && NameKey(D->GetBlueprintNameAsString()).Contains(Key))
						{
							Near.Add(D->GetBlueprintNameAsString());
						}
					}
					Result = FString::Printf(TEXT("{\"error\":\"no blueprint named %s in this session\",\"nearMatches\":%s}"), *BlueprintName.ReplaceCharWithEscapedChar(), *NearJson(Near));
					return;
				}
				Recipe = UFGBlueprintSettings::Get()->mBlueprintRecipeClass.LoadSynchronous();
				if (!Recipe)
				{
					Result = TEXT("{\"error\":\"the game's blueprint recipe did not load\"}");
					return;
				}
				Blueprints->SetActiveBlueprintHologramDescriptor(BlueprintDesc);
				ProductName = FString::Printf(TEXT("blueprint %s"), *BlueprintDesc->GetBlueprintNameAsString().ReplaceCharWithEscapedChar());
			}
			else if (!ResolveBuildRecipe(Query, Recipe, ProductName, Near))
			{
				Result = FString::Printf(TEXT("{\"error\":\"no buildable recipe matched\",\"nearMatches\":%s}"), *NearJson(Near));
				return;
			}

			APlayerController* PC = World->GetFirstPlayerController();
			AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
			const FVector Target(X * 100.0, Y * 100.0, Z * 100.0);

			AFGHologram* H = AFGHologram::SpawnHologramFromRecipe(Recipe, Char ? (AActor*)Char : (AActor*)World->GetWorldSettings(), Target, Char);
			if (!H)
			{
				Result = FString::Printf(TEXT("{\"error\":\"recipe %s has no hologram or spawn failed\"}"), *Recipe->GetName());
				return;
			}
			if (BlueprintDesc)
			{
				if (AFGBlueprintHologram* BH = Cast<AFGBlueprintHologram>(H))
				{
					FObjectProperty* DescProp = FindFProperty<FObjectProperty>(AFGBlueprintHologram::StaticClass(), TEXT("mBlueprintDescriptor"));
					if (!DescProp || !DescProp->GetObjectPropertyValue_InContainer(BH))
					{
						BH->SetBlueprintDescriptor(BlueprintDesc);
					}
				}
			}

			// build_mode: one of the hologram's own build modes, by name. With none given, a
			// hologram whose default mode is an on-lift mode is put in its first mode that is not,
			// as the build gun is when aimed at the floor.
			TArray<TSubclassOf<UFGBuildGunModeDescriptor>> Modes;
			H->GetSupportedBuildModes(Modes);
			auto ModeName = [](UClass* M) { return M ? UFGBuildGunModeDescriptor::GetDisplayName(TSubclassOf<UFGBuildGunModeDescriptor>(M)).ToString() : FString(); };
			auto IsLiftMode = [&ModeName](UClass* M) { return M && (M->GetName().Contains(TEXT("Lift")) || ModeName(M).Contains(TEXT("Lift"))); };
			auto UseMode = [H](UClass* M)
			{
				if (M && M->IsChildOf(UFGHologramBuildModeDescriptor::StaticClass()))
				{
					H->SetBuildModeOverride(TSubclassOf<UFGHologramBuildModeDescriptor>(M));
					return true;
				}
				return false;
			};
			FString ModeUsed;
			if (!BuildMode.IsEmpty())
			{
				const FString Key = NameKey(BuildMode);
				UClass* Pick = nullptr;
				for (const TSubclassOf<UFGBuildGunModeDescriptor>& M : Modes)
				{
					if (M && (NameKey(ModeName(M)) == Key || NameKey(M->GetName()) == Key))
					{
						Pick = M;
						break;
					}
				}
				for (const TSubclassOf<UFGBuildGunModeDescriptor>& M : Modes)
				{
					if (!Pick && M && (NameKey(ModeName(M)).Contains(Key) || NameKey(M->GetName()).Contains(Key)))
					{
						Pick = M;
					}
				}
				if (!Pick || !UseMode(Pick))
				{
					TArray<FString> Names;
					for (const TSubclassOf<UFGBuildGunModeDescriptor>& M : Modes)
					{
						Names.Add(M ? FString::Printf(TEXT("\"%s (%s)\""), *ModeName(M).ReplaceCharWithEscapedChar(), *M->GetName()) : TEXT("null"));
					}
					H->Destroy();
					Result = FString::Printf(TEXT("{\"error\":\"no build mode of %s matches %s\",\"buildModes\":[%s]}"), *ProductName, *BuildMode.ReplaceCharWithEscapedChar(), *FString::Join(Names, TEXT(",")));
					return;
				}
				ModeUsed = ModeName(Pick);
			}
			else if (IsLiftMode(H->GetDefaultBuildGunMode()))
			{
				for (const TSubclassOf<UFGBuildGunModeDescriptor>& M : Modes)
				{
					if (M && !IsLiftMode(M) && UseMode(M))
					{
						ModeUsed = ModeName(M);
						break;
					}
				}
			}
			FString ModesJson;
			if (Modes.Num() > 1)
			{
				TArray<FString> Names;
				for (const TSubclassOf<UFGBuildGunModeDescriptor>& M : Modes)
				{
					if (M)
					{
						Names.Add(FString::Printf(TEXT("\"%s\""), *ModeName(M).ReplaceCharWithEscapedChar()));
					}
				}
				ModesJson = FString::Printf(TEXT(",\"buildModes\":[%s]"), *FString::Join(Names, TEXT(",")));
				if (!ModeUsed.IsEmpty())
				{
					ModesJson += FString::Printf(TEXT(",\"buildMode\":\"%s\""), *ModeUsed.ReplaceCharWithEscapedChar());
				}
			}

			// Extractor holograms must snap onto a real resource-node actor: the vanilla
			// build gun hits the node's collider; a plain ground trace fails NeedsResourceNode.
			// A water extractor stands on water instead, wherever it is asked for.
			const bool bOnWater = H->GetBuildClass() && H->GetBuildClass()->IsChildOf(AFGBuildableWaterPump::StaticClass());
			if (!bOnWater && H->IsA(AFGResourceExtractorHologram::StaticClass()))
			{
				// The node asked for is the nearest one. A free node within 30 m goes before an
				// occupied one, and a node farther than that is never picked over a nearer one.
				constexpr double FreeFirst = 3000.0 * 3000.0;
				AFGResourceNodeBase* BestNode = nullptr;
				double BestD = 1e18;
				bool bBestFree = false;
				for (TObjectIterator<AFGResourceNodeBase> It; It; ++It)
				{
					AFGResourceNodeBase* N = *It;
					if (!N || !IsValid(N) || N->IsValidLowLevelFast(true) == false) continue;
					if (N->GetWorld() != World) continue;
					const double D = FVector::DistSquared2D(N->GetActorLocation(), Target);
					if (D >= 12000.0 * 12000.0) continue;
					const bool bFree = !N->IsOccupied() && D < FreeFirst;
					if ((bFree && !bBestFree) || (bFree == bBestFree && D < BestD))
					{
						BestD = D;
						BestNode = N;
						bBestFree = bFree;
					}
				}
				if (BestNode && BestD < 12000.0 * 12000.0) // within 120 m
				{
					FVector NodeLoc = BestNode->GetActorLocation();
					FHitResult NodeHit;
					bool bRealNodeHit = false;
					AActor* CoverActor = nullptr;
					// Real trace onto the deposit mesh (like the player's aim ray).
					const FVector NUp = NodeLoc + FVector(0, 0, 2000.0);
					const FVector NDn = NodeLoc - FVector(0, 0, 3000.0);
					FCollisionQueryParams NP(FName(TEXT("McpNodeTrace")));
					for (ECollisionChannel Ch : { ECC_Visibility, ECC_WorldStatic, ECC_GameTraceChannel1 })
					{
						if (!World->LineTraceSingleByChannel(NodeHit, NUp, NDn, Ch, NP))
						{
							continue;
						}
						if (NodeHit.GetActor() == BestNode)
						{
							bRealNodeHit = true;
							break;
						}
						AActor* Covering = NodeHit.GetActor();
						if (!CoverActor && Covering && (Covering->IsA(AFGDestructibleActor::StaticClass()) || Covering->GetClass()->GetName().Contains(TEXT("Destructible"))))
						{
							CoverActor = Covering;
						}
					}
					if (!bRealNodeHit)
					{
						NodeLoc.Z += 150.0;
						NodeHit = MakePointHit(NodeLoc, BestNode, FVector::UpVector);
						TArray<UActorComponent*> Comps;
						BestNode->GetComponents(Comps);
						for (UActorComponent* C : Comps)
						{
							if (UPrimitiveComponent* P = Cast<UPrimitiveComponent>(C)) { NodeHit.Component = P; break; }
						}
					}
					H->PreHologramPlacement(NodeHit, false);
					const bool bSnap = H->TrySnapToActor(NodeHit);
					H->SetHologramLocationAndRotation(NodeHit);
					H->UpdateHologramPlacement(NodeHit);
					H->UpdateHologramPlacement(NodeHit);
					if (bHasYaw)
					{
						AlignHologramYaw(H, NodeHit, static_cast<float>(Yaw));
					}
					const FVector HL = H->GetActorLocation();
					Result = FinishHoloBuild(H, World, TEXT("build"), bDry, bForce);
					if (Result.StartsWith(TEXT("{\"built\"")) || Result.StartsWith(TEXT("{\"dryRun\"")))
					{
						Result = Result.Left(Result.Len() - 1) + FString::Printf(TEXT(",\"product\":\"%s\",\"nodeSnap\":true,\"node\":\"%s\",\"nodeAt\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f}}"),
							*ProductName, *BestNode->GetClass()->GetName(),
							BestNode->GetActorLocation().X / 100.0, BestNode->GetActorLocation().Y / 100.0, BestNode->GetActorLocation().Z / 100.0);
					}
					else if (Result.StartsWith(TEXT("{\"error\"")))
					{
						Result = Result.Left(Result.Len() - 1) + FString::Printf(TEXT(",\"nodeSnap\":false,\"nodeWasOccupied\":%s,\"snapRet\":%s,\"realHit\":%s,\"node\":\"%s\",\"nodeAt\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f},\"holoAt\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f}}"),
							bBestFree ? TEXT("false") : TEXT("true"), bSnap ? TEXT("true") : TEXT("false"), bRealNodeHit ? TEXT("true") : TEXT("false"), *BestNode->GetClass()->GetName(),
							BestNode->GetActorLocation().X / 100.0, BestNode->GetActorLocation().Y / 100.0, BestNode->GetActorLocation().Z / 100.0,
							HL.X / 100.0, HL.Y / 100.0, HL.Z / 100.0);
						if (CoverActor)
						{
							Result = FString::Printf(TEXT("{\"error\":\"node covered by a destructible rock: it must be blown up first\",\"coveredBy\":\"%s\",\"coverObject\":\"%s\",\"placement\":%s}"),
								*CoverActor->GetClass()->GetName(), *CoverActor->GetPathName(), *Result);
						}
					}
					if (!ModesJson.IsEmpty() && Result.EndsWith(TEXT("}")))
					{
						Result = Result.LeftChop(1) + ModesJson + TEXT("}");
					}
					return;
				}
			}

			// Prefer a REAL engine trace hit (like the build gun's aim raycast): some
			// blueprint-side init logic only completes when it sees a fully populated
			// FHitResult (component, physics object, sweep data). Fall back to synthetic.
			FHitResult PlaceHit;
			const FVector TraceStart = Target + FVector(0, 0, 3000.0);
			const FVector TraceEnd = Target - FVector(0, 0, 5000.0);
			FCollisionQueryParams Params(FName(TEXT("McpBuildTrace")));
			bool bRealHit = false;
			for (ECollisionChannel Ch : { ECC_Visibility, ECC_WorldStatic, ECC_GameTraceChannel1 })
			{
				if (World->LineTraceSingleByChannel(PlaceHit, TraceStart, TraceEnd, Ch, Params))
				{
					bRealHit = true;
					break;
				}
			}

			// One placement pass: game code does snapping, grid alignment and ground adjust.
			if (bRealHit)
			{
				H->UpdateHologramPlacement(PlaceHit);
			}
			else
			{
				H->UpdateHologramPlacement(MakePointHit(Target, nullptr, FVector::UpVector));
			}

			// Apply the requested yaw through the build gun's own rotation input.
			const FHitResult YawHit = bRealHit ? PlaceHit : MakePointHit(Target, nullptr, FVector::UpVector);
			AlignHologramYaw(H, YawHit, static_cast<float>(Yaw));

			// flat_z: force the hologram onto one absolute plane (level floors regardless of terrain).
			if (bFlat)
			{
				const FVector FlatLoc(Target.X, Target.Y, FlatZ * 100.0);
				H->SetHologramLocationAndRotation(MakePointHit(FlatLoc, nullptr, FVector::UpVector));
				H->SetActorLocation(FlatLoc);
			}

			if (bZoop)
			{
				AFGBuildableHologram* BH = Cast<AFGBuildableHologram>(H);
				if (!BH || !BH->CanBeZooped())
				{
					H->Destroy();
					Result = FString::Printf(TEXT("{\"error\":\"%s cannot be zooped\"}"), *ProductName);
					return;
				}
				const int32 Longest = FMath::Max3(FMath::Abs(Zoop.X), FMath::Abs(Zoop.Y), FMath::Abs(Zoop.Z)) + 1;
				const int32 GameMax = BH->GetMaxZoopAmount();
				if (Longest > GameMax)
				{
					BH->SetMaxZoopAmount(Longest);
				}
				BH->SetZoopAmount(Zoop);
				// pieces counts the first piece with the extra ones (instances).
				ModesJson += FString::Printf(TEXT(",\"zoop\":{\"asked\":[%d,%d,%d],\"pieces\":%d,\"instances\":%d,\"gameMax\":%d}"),
					Zoop.X, Zoop.Y, Zoop.Z, BH->GetZoopInstanceTransforms().Num() + 1, BH->GetZoopInstanceTransforms().Num(), GameMax);
			}

			// Conveyor/pipeline attachments (splitters, mergers) must snap onto an existing
			// line: reproduce the build gun's snap so vanilla "must be built on ..." rules pass.
			if (H->IsA(AFGConveyorAttachmentHologram::StaticClass()) || H->IsA(AFGPipelineAttachmentHologram::StaticClass()))
			{
				// The line nearest the target: the closest point on a belt's or pipe's spline, or on
				// a lift's run between its two ends, within 2 m. Without one, the attachment is
				// placed where it was aimed (on the floor).
				AFGBuildable* BestLine = nullptr;
				FVector BestPoint = FVector::ZeroVector;
				double BestD = 200.0 * 200.0;
				for (TActorIterator<AFGBuildable> It(World); It; ++It)
				{
					AFGBuildable* B = *It;
					if (!B || !IsValid(B))
					{
						continue;
					}
					FVector Closest;
					if (AFGBuildableConveyorBelt* Belt = Cast<AFGBuildableConveyorBelt>(B))
					{
						USplineComponent* Sp = Belt->GetSplineComponent();
						if (!Sp)
						{
							continue;
						}
						Closest = Sp->FindLocationClosestToWorldLocation(Target, ESplineCoordinateSpace::World);
					}
					else if (AFGBuildableConveyorLift* Lift = Cast<AFGBuildableConveyorLift>(B))
					{
						UFGFactoryConnectionComponent* C0 = Lift->GetConnection0();
						UFGFactoryConnectionComponent* C1 = Lift->GetConnection1();
						if (!C0 || !C1)
						{
							continue;
						}
						Closest = FMath::ClosestPointOnSegment(Target, C0->GetComponentLocation(), C1->GetComponentLocation());
					}
					else if (AFGBuildablePipeline* Pipe = Cast<AFGBuildablePipeline>(B))
					{
						USplineComponent* Sp = Pipe->GetSplineComponent();
						if (!Sp)
						{
							continue;
						}
						Closest = Sp->FindLocationClosestToWorldLocation(Target, ESplineCoordinateSpace::World);
					}
					else
					{
						continue;
					}
					const double D = FVector::DistSquared(Closest, Target);
					if (D < BestD)
					{
						BestD = D;
						BestLine = B;
						BestPoint = Closest;
					}
				}
				if (BestLine)
				{
					// Hit the line at that point, carrying one of its real primitive components:
					// IsValidHitResult only accepts conveyor hits.
					FHitResult SnapHit = MakePointHit(BestPoint, BestLine, -FVector::UpVector);
					for (UActorComponent* Cc : BestLine->GetComponents())
					{
						if (UPrimitiveComponent* P = Cast<UPrimitiveComponent>(Cc)) { SnapHit.Component = P; break; }
					}
					H->PreHologramPlacement(SnapHit, false);
					H->TryUpgrade(SnapHit);          // upgrade path: replace line segment with attachment
					H->TrySnapToActor(SnapHit);      // plain snap onto the line
					H->UpdateHologramPlacement(SnapHit);
					ModesJson += FString::Printf(TEXT(",\"snappedTo\":\"%s\",\"snapAt\":{\"x\":%.2f,\"y\":%.2f,\"z\":%.2f}"),
						*BestLine->GetClass()->GetName(), BestPoint.X / 100.0, BestPoint.Y / 100.0, BestPoint.Z / 100.0);
				}
			}

			Result = FinishHoloBuild(H, World, TEXT("build"), bDry, bForce);
			if (Result.StartsWith(TEXT("{\"built\"")) || Result.StartsWith(TEXT("{\"dryRun\"")))
			{
				Result = Result.Left(Result.Len() - 1) + FString::Printf(TEXT(",\"product\":\"%s\"}"), *ProductName);
			}
			if (!ModesJson.IsEmpty() && Result.EndsWith(TEXT("}")))
			{
				Result = Result.LeftChop(1) + ModesJson + TEXT("}");
			}
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	UFGFactoryConnectionComponent* FindConnectorNear(UWorld* World, const FVector& P, double RadiusUU, bool bWantOutput, FString& OutInfo)
	{
		UFGFactoryConnectionComponent* Best = nullptr;
		float BestDist = 1e30f;
		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
			AFGBuildable* B = *It;
			if (!B || !IsValid(B) || B->IsValidLowLevelFast(true) == false) continue;
			TArray<UFGFactoryConnectionComponent*> Comps;
			B->GetComponents<UFGFactoryConnectionComponent>(Comps);
			for (UFGFactoryConnectionComponent* C : Comps)
			{
				if (!C) continue;
				const bool bOut = C->GetDirection() == EFactoryConnectionDirection::FCD_OUTPUT;
				if (bOut != bWantOutput) continue;
				const float D = FVector::Dist(C->GetComponentLocation(), P);
				if (D > RadiusUU || D >= BestDist) continue;
				Best = C;
				BestDist = D;
			}
		}
		if (Best)
		{
			AFGBuildable* Owner = Best->GetOuterBuildable();
			OutInfo = FString::Printf(TEXT("{\"class\":\"%s\",\"distance_m\":%.1f,\"connectedBefore\":%s}"),
				Owner ? *Owner->GetClass()->GetName() : TEXT("?"),
				BestDist / 100.0,
				Best->IsConnected() ? TEXT("true") : TEXT("false"));
		}
		return Best;
	}

	// Puts a refund into the player's inventory, and what does not fit into a dismantle crate
	// at CrateAt, as the build gun does. Ignore lists actors the crate may overlap.
	void GiveRefund(UWorld* World, const TArray<FInventoryStack>& Refund, const FVector& CrateAt, const TArray<AActor*>& Ignore, int32& OutToPlayer, int32& OutToCrate)
	{
		OutToPlayer = 0;
		OutToCrate = 0;
		APlayerController* PC = World->GetFirstPlayerController();
		AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
		UFGInventoryComponent* PlayerInv = Char ? Char->GetInventory() : nullptr;
		TArray<FInventoryStack> Leftover;
		for (const FInventoryStack& S : Refund)
		{
			if (!S.HasItems())
			{
				continue;
			}
			const int32 Added = PlayerInv ? PlayerInv->AddStack(S, true) : 0;
			OutToPlayer += Added;
			if (Added < S.NumItems)
			{
				Leftover.Add(FInventoryStack(S.NumItems - Added, S.Item.GetItemClass()));
			}
		}
		if (Leftover.Num() > 0)
		{
			FSpawnInventoryCrateParameters CrateParams;
			CrateParams.ActorsToIgnore.Append(Ignore);
			AFGItemPickup_Spawnable::SpawnInventoryCrate(World, Leftover, CrateAt, CrateParams);
			for (const FInventoryStack& S : Leftover)
			{
				OutToCrate += S.NumItems;
			}
		}
	}

	FMcpToolResult ToolDismantle(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0, Z = 0;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
		{
			return {true, TEXT("{\"error\":\"arguments x,y,z (meters) required\"}")};
		}
		double Radius = 30.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);
		FString NameFilter;
		Args->TryGetStringField(TEXT("name"), NameFilter);
		bool bApply = true;
		Args->TryGetBoolField(TEXT("apply"), bApply);
		bool bForce = false;
		Args->TryGetBoolField(TEXT("force"), bForce);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		TWeakObjectPtr<AActor> Dismantled;
		FString DismantledClass;
		int32 NumChildren = 0;
		int32 RefundedToPlayer = 0;
		int32 RefundedToCrate = 0;
		RunOnGameThread([&World, X, Y, Z, Radius, &NameFilter, bApply, &Result, &Dismantled, &DismantledClass, &NumChildren, &RefundedToPlayer, &RefundedToCrate]()
		{
			const FVector Center(X * 100.0, Y * 100.0, Z * 100.0);
			const FString F = LowerUnicode(NameFilter);
			AFGBuildable* Target = nullptr;
			float BestDist = TNumericLimits<float>::Max();
			for (TActorIterator<AFGBuildable> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				AFGBuildable* B = *It;
				if (!B || !IsValid(B) || B->IsValidLowLevelFast(true) == false) continue;
				if (!F.IsEmpty() && !LowerUnicode(B->GetClass()->GetName()).Contains(F)) continue;
				const float D = FVector::DistSquared(B->GetActorLocation(), Center);
				if (D > static_cast<float>(Radius * Radius) * 10000.0f) continue;
				if (D < BestDist)
				{
					BestDist = D;
					Target = B;
				}
			}
			if (!Target)
			{
				Result = TEXT("{\"error\":\"no buildable in radius\"}");
				return;
			}
			const FString Cls = Target->GetClass()->GetName();
			if (!bApply)
			{
				Result = FString::Printf(TEXT("{\"target\":\"%s\",\"distance_m\":%.1f,\"apply\":false}"), *Cls, FMath::Sqrt(BestDist) / 100.0);
				return;
			}
			if (!IFGDismantleInterface::Execute_CanDismantle(Target))
			{
				Result = FString::Printf(TEXT("{\"error\":\"the game does not allow dismantling this\",\"class\":\"%s\"}"), *Cls);
				return;
			}

			// Refund like the build gun: the build cost and anything the building holds, from the
			// building and the children dismantled with it, into the player's inventory, and what
			// does not fit into a dismantle crate at the building.
			TArray<AActor*> ToDismantle;
			ToDismantle.Add(Target);
			TArray<AActor*> Children;
			IFGDismantleInterface::Execute_GetChildDismantleActors(Target, Children);
			for (AActor* Child : Children)
			{
				if (Child && IsValid(Child) && Child->Implements<UFGDismantleInterface>())
				{
					ToDismantle.AddUnique(Child);
				}
			}
			TArray<FInventoryStack> Refund;
			for (AActor* A : ToDismantle)
			{
				TArray<FInventoryStack> Part;
				IFGDismantleInterface::Execute_GetDismantleRefund(A, Part, false);
				Refund.Append(Part);
			}

			int32 ToPlayer = 0;
			int32 ToCrate = 0;
			GiveRefund(World, Refund, Target->GetActorLocation(), ToDismantle, ToPlayer, ToCrate);

			for (AActor* A : ToDismantle)
			{
				IFGDismantleInterface::Execute_Dismantle(A);
			}
			Dismantled = Target;
			DismantledClass = Cls;
			NumChildren = ToDismantle.Num() - 1;
			RefundedToPlayer = ToPlayer;
			RefundedToCrate = ToCrate;
		});
		if (!Result.IsEmpty())
		{
			return {false, Result};
		}
		if (DismantledClass.IsEmpty())
		{
			return {true, TEXT("{\"error\":\"game thread timeout\"}")};
		}

		// The game removes a dismantled building once its dismantle effect has played, some
		// frames later, so the building is checked again until it is gone or 5 s have passed.
		bool bGone = false;
		const double WaitStart = FPlatformTime::Seconds();
		while (true)
		{
			RunOnGameThread([&Dismantled, &bGone]()
			{
				const AActor* A = Dismantled.Get();
				bGone = !A || A->IsActorBeingDestroyed();
			});
			if (bGone || FPlatformTime::Seconds() - WaitStart > 5.0)
			{
				break;
			}
			FPlatformProcess::Sleep(0.1f);
		}
		if (!bGone && bForce)
		{
			RunOnGameThread([&Dismantled, &bGone]()
			{
				if (AActor* A = Dismantled.Get())
				{
					A->K2_DestroyActor();
				}
				const AActor* After = Dismantled.Get();
				bGone = !After || After->IsActorBeingDestroyed();
			});
		}
		Result = FString::Printf(TEXT("{\"dismantled\":\"%s\",\"gone\":%s,\"children\":%d,\"refundedToPlayer\":%d,\"refundedToCrate\":%d}"),
			*DismantledClass, bGone ? TEXT("true") : TEXT("false"), NumChildren, RefundedToPlayer, RefundedToCrate);
		return {false, Result};
	}

	FMcpToolResult ToolBuildMany(const TSharedPtr<FJsonObject>& Args)
	{
		const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
		if (!Args->TryGetArrayField(TEXT("items"), Items) || !Items || Items->IsEmpty())
		{
			return {true, TEXT("{\"error\":\"items[] required\"}")};
		}
		FString Results;
		int32 Built = 0, Failed = 0, N = 0;
		for (const TSharedPtr<FJsonValue>& V : *Items)
		{
			const TSharedPtr<FJsonObject>* IO = nullptr;
			if (!V->TryGetObject(IO) || !IO || !(*IO).IsValid()) continue;
			FMcpToolResult R = ToolBuild(*IO);
			++N;
			if (R.Text.Contains(TEXT("\"built\"")) || R.Text.Contains(TEXT("\"valid\":true"))) ++Built; else ++Failed;
			if (!Results.IsEmpty()) Results += TEXT(",");
			Results += R.Text;
		}
		return {false, FString::Printf(TEXT("{\"requested\":%d,\"processed\":%d,\"built\":%d,\"failed\":%d,\"results\":[%s]}"),
			Items->Num(), N, Built, Failed, *Results)};
	}

	// Where a belt hologram's spline runs, in world metres, and the poles it would place: read
	// before the hologram is built or thrown away, so a dry run shows the real planned path.
	FString BeltPathJson(AFGHologram* H)
	{
		TArray<FString> Points;
		double LengthM = 0;
		for (UClass* C = H->GetClass(); C; C = C->GetSuperClass())
		{
			FObjectProperty* SplineProp = FindFProperty<FObjectProperty>(C, TEXT("mSplineComponent"));
			if (!SplineProp)
			{
				continue;
			}
			if (const USplineComponent* Spline = Cast<USplineComponent>(SplineProp->GetObjectPropertyValue_InContainer(H)))
			{
				for (int32 i = 0; i < Spline->GetNumberOfSplinePoints(); ++i)
				{
					const FVector P = Spline->GetLocationAtSplinePoint(i, ESplineCoordinateSpace::World);
					Points.Add(FString::Printf(TEXT("{\"x\":%.2f,\"y\":%.2f,\"z\":%.2f}"), P.X / 100.0, P.Y / 100.0, P.Z / 100.0));
				}
				LengthM = Spline->GetSplineLength() / 100.0;
			}
			break;
		}
		TArray<FString> Poles;
		for (UClass* C = H->GetClass(); C; C = C->GetSuperClass())
		{
			FObjectProperty* PoleProp = FindFProperty<FObjectProperty>(C, TEXT("mChildPoleHologram"));
			if (!PoleProp)
			{
				continue;
			}
			for (int32 i = 0; i < PoleProp->ArrayDim; ++i)
			{
				const AFGPoleHologram* Pole = Cast<AFGPoleHologram>(PoleProp->GetObjectPropertyValue(PoleProp->ContainerPtrToValuePtr<void>(H, i)));
				if (Pole && !Pole->IsHidden())
				{
					const FVector L = Pole->GetActorLocation();
					Poles.Add(FString::Printf(TEXT("{\"end\":%d,\"x\":%.2f,\"y\":%.2f,\"z\":%.2f,\"height\":%.2f}"), i, L.X / 100.0, L.Y / 100.0, L.Z / 100.0, Pole->GetPoleHeight() / 100.0));
				}
			}
			break;
		}
		return FString::Printf(TEXT("{\"lengthM\":%.2f,\"points\":[%s],\"poles\":[%s]}"), LengthM, *FString::Join(Points, TEXT(",")), *FString::Join(Poles, TEXT(",")));
	}

	enum class EMcpLineKind : uint8 { Conveyor, Pipe, Hyper, Rail, Other };

	// What kind of line a recipe builds, from the buildable class it produces.
	EMcpLineKind LineKindOf(TSubclassOf<UFGRecipe> Recipe)
	{
		for (const FItemAmount& P : UFGRecipe::GetProducts(Recipe))
		{
			UClass* PCls = P.ItemClass;
			if (!PCls || !PCls->IsChildOf(UFGBuildingDescriptor::StaticClass()))
			{
				continue;
			}
			UClass* B = UFGBuildingDescriptor::GetBuildableClass(TSubclassOf<UFGBuildingDescriptor>(PCls)).Get();
			if (!B)
			{
				continue;
			}
			if (B->IsChildOf(AFGBuildableConveyorBase::StaticClass()))
			{
				return EMcpLineKind::Conveyor;
			}
			if (B->IsChildOf(AFGBuildablePipeHyper::StaticClass()))
			{
				return EMcpLineKind::Hyper;
			}
			if (B->IsChildOf(AFGBuildablePipeline::StaticClass()))
			{
				return EMcpLineKind::Pipe;
			}
			if (B->IsChildOf(AFGBuildableRailroadTrack::StaticClass()))
			{
				return EMcpLineKind::Rail;
			}
		}
		return EMcpLineKind::Other;
	}

	const TCHAR* LineKindName(EMcpLineKind Kind)
	{
		switch (Kind)
		{
		case EMcpLineKind::Conveyor: return TEXT("conveyor");
		case EMcpLineKind::Pipe: return TEXT("pipe");
		case EMcpLineKind::Hyper: return TEXT("hypertube");
		case EMcpLineKind::Rail: return TEXT("railway");
		default: return TEXT("other");
		}
	}

	bool LineConnIsConnected(const UFGConnectionComponent* C)
	{
		if (const UFGFactoryConnectionComponent* F = Cast<UFGFactoryConnectionComponent>(C))
		{
			return F->IsConnected();
		}
		if (const UFGPipeConnectionComponentBase* P = Cast<UFGPipeConnectionComponentBase>(C))
		{
			return P->IsConnected();
		}
		if (const UFGRailroadTrackConnectionComponent* R = Cast<UFGRailroadTrackConnectionComponent>(C))
		{
			return R->IsConnected();
		}
		return false;
	}

	// The nearest free connector of a pipe, hypertube or railway within RadiusUU of P, skipping Exclude.
	UFGConnectionComponent* FindLineConnectorNear(UWorld* World, const FVector& P, double RadiusUU, EMcpLineKind Kind, const UFGConnectionComponent* Exclude, FString& OutInfo)
	{
		UClass* Want = Kind == EMcpLineKind::Pipe ? UFGPipeConnectionComponent::StaticClass()
			: Kind == EMcpLineKind::Hyper ? UFGPipeConnectionComponentHyper::StaticClass()
			: Kind == EMcpLineKind::Rail ? UFGRailroadTrackConnectionComponent::StaticClass()
			: nullptr;
		if (!Want)
		{
			return nullptr;
		}
		UFGConnectionComponent* Best = nullptr;
		double BestDist = RadiusUU;
		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			AFGBuildable* B = *It;
			if (!B || !IsValid(B))
			{
				continue;
			}
			TArray<UFGConnectionComponent*> Comps;
			B->GetComponents<UFGConnectionComponent>(Comps);
			for (UFGConnectionComponent* C : Comps)
			{
				if (!C || C == Exclude || !C->IsA(Want) || LineConnIsConnected(C))
				{
					continue;
				}
				const double D = FVector::Dist(C->GetComponentLocation(), P);
				if (D <= BestDist)
				{
					Best = C;
					BestDist = D;
				}
			}
		}
		if (Best)
		{
			AActor* Owner = Best->GetOwner();
			OutInfo = FString::Printf(TEXT("{\"class\":\"%s\",\"distance_m\":%.1f,\"connectedBefore\":false}"),
				Owner ? *Owner->GetClass()->GetName() : TEXT("?"), BestDist / 100.0);
		}
		return Best;
	}

	// The buildable class a line recipe builds.
	UClass* LineBuildableClass(TSubclassOf<UFGRecipe> Recipe)
	{
		for (const FItemAmount& P : UFGRecipe::GetProducts(Recipe))
		{
			UClass* PCls = P.ItemClass;
			if (!PCls || !PCls->IsChildOf(UFGBuildingDescriptor::StaticClass()))
			{
				continue;
			}
			if (UClass* Bld = UFGBuildingDescriptor::GetBuildableClass(TSubclassOf<UFGBuildingDescriptor>(PCls)).Get())
			{
				return Bld;
			}
		}
		return nullptr;
	}

	// The free end of a line of LineClass nearest P within RadiusUU: where the next line of a
	// route starts.
	UFGConnectionComponent* LineFindFreeEnd(UWorld* World, const FVector& P, double RadiusUU, UClass* LineClass, FString& OutInfo)
	{
		UFGConnectionComponent* Best = nullptr;
		double BestDist = RadiusUU;
		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			AFGBuildable* Bld = *It;
			if (!Bld || !IsValid(Bld) || !Bld->IsA(LineClass))
			{
				continue;
			}
			TArray<UFGConnectionComponent*> Comps;
			Bld->GetComponents<UFGConnectionComponent>(Comps);
			for (UFGConnectionComponent* C : Comps)
			{
				if (!C || LineConnIsConnected(C))
				{
					continue;
				}
				const double D = FVector::Dist(C->GetComponentLocation(), P);
				if (D <= BestDist)
				{
					Best = C;
					BestDist = D;
				}
			}
		}
		if (Best)
		{
			OutInfo = FString::Printf(TEXT("{\"class\":\"%s\",\"distance_m\":%.1f,\"connectedBefore\":false}"), *Best->GetOwner()->GetClass()->GetName(), BestDist / 100.0);
		}
		return Best;
	}

	// The world position of the last point of a line hologram's spline.
	bool LineSplineEnd(AFGHologram* H, FVector& Out)
	{
		for (UClass* C = H->GetClass(); C; C = C->GetSuperClass())
		{
			FObjectProperty* SplineProp = FindFProperty<FObjectProperty>(C, TEXT("mSplineComponent"));
			if (!SplineProp)
			{
				continue;
			}
			const USplineComponent* Spline = Cast<USplineComponent>(SplineProp->GetObjectPropertyValue_InContainer(H));
			if (!Spline || Spline->GetNumberOfSplinePoints() == 0)
			{
				return false;
			}
			Out = Spline->GetLocationAtSplinePoint(Spline->GetNumberOfSplinePoints() - 1, ESplineCoordinateSpace::World);
			return true;
		}
		return false;
	}

	// True when every reason a hologram gives against placing it is FGCDInitializing or a soft
	// warning (none at all counts too): the reasons Construct goes ahead with.
	bool HoloOnlySoftReasons(AFGHologram* H)
	{
		TArray<TSubclassOf<UFGConstructDisqualifier>> Dq;
		H->GetConstructDisqualifiers(Dq);
		for (TSubclassOf<UFGConstructDisqualifier> D : Dq)
		{
			if (!D || !(LowerUnicode(D->GetName()).Contains(TEXT("initializing")) || UFGConstructDisqualifier::GetIsSoftDisqualifier(D)))
			{
				return false;
			}
		}
		return true;
	}

	// One frame for a hologram and the child holograms it shows (supports, ends).
	void HoloTickWithChildren(AFGHologram* H)
	{
		if (!H->HasActorBegunPlay())
		{
			H->DispatchBeginPlay();
		}
		H->Tick(0.05f);
		for (AFGHologram* Child : H->GetHologramChildren())
		{
			if (Child && IsValid(Child))
			{
				if (!Child->HasActorBegunPlay())
				{
					Child->DispatchBeginPlay();
				}
				Child->Tick(0.05f);
			}
		}
	}

	FMcpToolResult ToolBuildBelt(const TSharedPtr<FJsonObject>& Args)
	{
		double FX = 0, FY = 0, FZ = 0, TX = 0, TY = 0, TZ = 0;
		if (!Args->TryGetNumberField(TEXT("from_x"), FX) || !Args->TryGetNumberField(TEXT("from_y"), FY) || !Args->TryGetNumberField(TEXT("from_z"), FZ) ||
			!Args->TryGetNumberField(TEXT("to_x"), TX) || !Args->TryGetNumberField(TEXT("to_y"), TY) || !Args->TryGetNumberField(TEXT("to_z"), TZ))
		{
			return {true, TEXT("{\"error\":\"from_x,from_y,from_z,to_x,to_y,to_z (meters) required\"}")};
		}
		double Radius = 6.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);
		FString BeltQuery = TEXT("Conveyor Belt Mk1");
		Args->TryGetStringField(TEXT("query"), BeltQuery);
		// mode: "straight" (orthogonal, only 90-degree corners) or "curve" (free spline),
		// mirroring the in-game build-mode toggle. via: intermediate anchor points [m].
		FString BeltMode;
		Args->TryGetStringField(TEXT("mode"), BeltMode);
		int32 MaxSteps = 10;
		Args->TryGetNumberField(TEXT("max_steps"), MaxSteps);
		MaxSteps = FMath::Clamp(MaxSteps, 1, 40);
		bool DryRun = false;
		Args->TryGetBoolField(TEXT("dry_run"), DryRun);
		const bool bDry = DryRun;
		bool bForce = false;
		Args->TryGetBoolField(TEXT("force"), bForce);
		TArray<FVector> ViaPts;
		if (const TArray<TSharedPtr<FJsonValue>>* ViaArr = nullptr; Args->TryGetArrayField(TEXT("via"), ViaArr))
		{
			for (const TSharedPtr<FJsonValue>& V : *ViaArr)
			{
				const TSharedPtr<FJsonObject>* VO = nullptr;
				if (!V->TryGetObject(VO) || !VO) continue;
				double vx = 0, vy = 0, vz = 0;
				(*VO)->TryGetNumberField(TEXT("x"), vx);
				(*VO)->TryGetNumberField(TEXT("y"), vy);
				(*VO)->TryGetNumberField(TEXT("z"), vz);
				ViaPts.Add(FVector(vx * 100.0, vy * 100.0, vz * 100.0));
			}
		}

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, FX, FY, FZ, TX, TY, TZ, Radius, &BeltQuery, &BeltMode, MaxSteps, bDry, DryRun, bForce, &ViaPts, &Result]()
		{
			const FVector A(FX * 100.0, FY * 100.0, FZ * 100.0);
			const FVector B(TX * 100.0, TY * 100.0, TZ * 100.0);
			TSubclassOf<UFGRecipe> Recipe = nullptr;
			FString ProductName;
			TArray<FString> Near;
			if (!ResolveBuildRecipe(BeltQuery, Recipe, ProductName, Near))
			{
				Result = FString::Printf(TEXT("{\"error\":\"no line recipe matched\",\"nearMatches\":%s}"), *NearJson(Near));
				return;
			}
			const EMcpLineKind Kind = LineKindOf(Recipe);
			if (Kind == EMcpLineKind::Other)
			{
				Result = FString::Printf(TEXT("{\"error\":\"%s is not a line (belt, lift, pipe, hypertube or railway track): use build\"}"), *ProductName);
				return;
			}

			// Each end snaps to a connector within radius_m when there is one (a belt starts at an
			// output and ends at an input; pipes, hypertubes and tracks take any free end), and
			// otherwise stands on a support on the surface below the point, raised to its height.
			FString AInfo, BInfo;
			UFGConnectionComponent* OutConn = nullptr;
			UFGConnectionComponent* InConn = nullptr;
			if (Kind == EMcpLineKind::Conveyor)
			{
				OutConn = FindConnectorNear(World, A, Radius * 100.0, true, AInfo);
				InConn = FindConnectorNear(World, B, Radius * 100.0, false, BInfo);
			}
			else
			{
				OutConn = FindLineConnectorNear(World, A, Radius * 100.0, Kind, nullptr, AInfo);
				InConn = FindLineConnectorNear(World, B, Radius * 100.0, Kind, OutConn, BInfo);
			}

			APlayerController* PC = World->GetFirstPlayerController();
			AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
			UClass* LineClass = LineBuildableClass(Recipe);

			// The surface straight below P, which a player aims at to stand a support there.
			auto GroundBelow = [&](const FVector& P, FHitResult& Out) -> bool
			{
				FCollisionQueryParams Q(SCENE_QUERY_STAT(McpLineGround), true, Char);
				return World->LineTraceSingleByChannel(Out, P + FVector(0, 0, 100.0), P - FVector(0, 0, 10000.0), ECC_Visibility, Q);
			};
			// What a player aims at to raise a support to height Zcm: a level ray from the player's
			// side through the point at that height on the support's vertical axis.
			auto HeightAim = [&](const FVector& Base, double Zcm) -> FHitResult
			{
				const FVector Axis(Base.X, Base.Y, Zcm);
				FVector Dir = Char ? Axis - Char->GetActorLocation() : FVector(1.0, 0.0, 0.0);
				Dir.Z = 0.0;
				if (!Dir.Normalize())
				{
					Dir = FVector(1.0, 0.0, 0.0);
				}
				FHitResult Aim = MakePointHit(Axis, nullptr, -Dir);
				Aim.TraceStart = Axis - Dir * 2000.0;
				Aim.TraceEnd = Axis + Dir * 2000.0;
				return Aim;
			};
			auto ConnAim = [](UFGConnectionComponent* C) -> FHitResult
			{
				return MakePointHit(C->GetComponentLocation(), C->GetOwner(), C->GetForwardVector());
			};
			// The support hologram at one end of a line (0 start, 1 end), where the line has them.
			auto EndSupport = [](AFGHologram* Ho, int32 Index) -> AFGPoleHologram*
			{
				for (UClass* C = Ho->GetClass(); C; C = C->GetSuperClass())
				{
					if (FObjectProperty* PoleProp = FindFProperty<FObjectProperty>(C, TEXT("mChildPoleHologram")))
					{
						return Index < PoleProp->ArrayDim ? Cast<AFGPoleHologram>(PoleProp->GetObjectPropertyValue(PoleProp->ContainerPtrToValuePtr<void>(Ho, Index))) : nullptr;
					}
				}
				return nullptr;
			};
			// After the game has set a support's height from the aim: when that is not the height
			// asked, set it directly and let the line follow, as the game does after each aim.
			auto HoldHeight = [&](AFGHologram* Ho, int32 Index, const FHitResult& Aim, double Zcm, bool& bForced)
			{
				AFGPoleHologram* Pole = EndSupport(Ho, Index);
				if (!Pole || Pole->IsHidden())
				{
					return;
				}
				const double Want = Zcm - Pole->GetActorLocation().Z;
				if (FMath::Abs(Pole->GetPoleHeight() - Want) <= 25.0)
				{
					return;
				}
				Pole->SetPoleHeight(static_cast<float>(Want));
				Ho->PostHologramPlacement(Aim, false);
				bForced = true;
			};
			// One click as a player makes it: aim, let the hologram settle, click. 1: the game
			// reports the line placed; 0: the click moved it to its next step; -1: refused throughout.
			// A click is a press, DoMultiStepPlacement(false); true stands for a quick release, which
			// takes a step's defaults, and is tried only when a press does nothing.
			// A hologram and each support it shows keep FGCDInitializing until they have ticked a few
			// frames. Construct goes ahead with it (FinishHoloBuild), and so does a click: after a few
			// frames, when only initializing or soft reasons remain (with force, also those for
			// clipping), they are cleared before clicking.
			TArray<FString> ClickForced;
			auto Click = [&](AFGHologram* Ho, const FHitResult& Aim, TFunctionRef<void()> AfterAim) -> int32
			{
				AFGSplineHologram* SH = Cast<AFGSplineHologram>(Ho);
				const ESplineHologramBuildStep Before = SH ? SH->GetCurrentBuildStep() : ESplineHologramBuildStep::SHBS_FindStart;
				auto Moved = [&]() { return SH && SH->GetCurrentBuildStep() != Before; };
				auto Press = [&]() -> int32
				{
					for (const bool bRelease : {false, true})
					{
						if (Ho->DoMultiStepPlacement(bRelease))
						{
							return 1;
						}
						if (Moved())
						{
							return 0;
						}
					}
					return -1;
				};
				for (int32 t = 0; t < 100; ++t)
				{
					Ho->UpdateHologramPlacement(Aim);
					AfterAim();
					if (const int32 R = Press(); R >= 0)
					{
						return R;
					}
					if (t >= 4)
					{
						bool bCleared = false;
						if (HoloOnlySoftReasons(Ho))
						{
							Ho->ResetConstructDisqualifiers();
							for (AFGHologram* Child : Ho->GetHologramChildren())
							{
								if (Child && IsValid(Child))
								{
									Child->ResetConstructDisqualifiers();
								}
							}
							bCleared = true;
						}
						else if (bForce)
						{
							bCleared = ForcePast(Ho, ClickForced);
						}
						if (bCleared)
						{
							if (const int32 R = Press(); R >= 0)
							{
								return R;
							}
						}
					}
					HoloTickWithChildren(Ho);
				}
				return -1;
			};
			auto StepName = [](AFGHologram* Ho) -> const TCHAR*
			{
				AFGSplineHologram* SH = Cast<AFGSplineHologram>(Ho);
				if (!SH)
				{
					return TEXT("placement");
				}
				switch (SH->GetCurrentBuildStep())
				{
				case ESplineHologramBuildStep::SHBS_FindStart: return TEXT("start");
				case ESplineHologramBuildStep::SHBS_AdjustStartingPole: return TEXT("start height");
				case ESplineHologramBuildStep::SHBS_PlacePoleOrSnapEnding: return TEXT("end");
				case ESplineHologramBuildStep::SHBS_AdjustPole: return TEXT("end height");
				default: return TEXT("placement");
				}
			};
			// Native build modes: read mBuildModeStraight / mBuildModeCurve off the hologram
			// (blueprint classes, names not hardcoded) and override.
			FString ModeNote;
			auto ApplyMode = [&](AFGHologram* Ho)
			{
				if (BeltMode.IsEmpty())
				{
					return;
				}
				const bool bCurve = BeltMode.Equals(TEXT("curve"), ESearchCase::IgnoreCase);
				const FName PropName(bCurve ? TEXT("mBuildModeCurve") : TEXT("mBuildModeStraight"));
				UClass* ModeCls = nullptr;
				for (UClass* C = Ho->GetClass(); C && !ModeCls; C = C->GetSuperClass())
				{
					if (FClassProperty* CP = FindFProperty<FClassProperty>(C, PropName))
					{
						ModeCls = Cast<UClass>(CP->GetObjectPropertyValue_InContainer(Ho));
					}
				}
				if (ModeCls)
				{
					Ho->SetBuildModeOverride(ModeCls);
					ModeNote = bCurve ? TEXT("curve") : TEXT("straight");
				}
				else
				{
					ModeNote = FString::Printf(TEXT("mode '%s' unavailable"), *BeltMode);
				}
			};

			// One leg per stop: from the start to each via point in turn, then to the end. The game
			// places one line per placement, so each via point ends a line on a support at that
			// height and the next line starts on its end, as a player builds a route.
			TArray<FVector> Stops = ViaPts;
			Stops.Add(B);
			TArray<FString> Legs;
			UFGConnectionComponent* LegFromConn = OutConn;
			FString LegFromInfo = AInfo;
			FVector LegFrom = A;
			FString Failure;
			bool bAllOk = true;
			for (int32 Leg = 0; Leg < Stops.Num(); ++Leg)
			{
				const bool bLast = Leg == Stops.Num() - 1;
				UFGConnectionComponent* LegToConn = bLast ? InConn : nullptr;
				const FString LegToInfo = bLast ? BInfo : FString();
				const FVector LegTo = Stops[Leg];
				FString LiftNote;
				ClickForced.Empty();

				// Each end either snaps to a connector or stands on a support on the surface below
				// its point, raised to the point's height.
				FHitResult StartAim;
				FVector StartBase = LegFrom;
				if (LegFromConn)
				{
					StartAim = ConnAim(LegFromConn);
				}
				else if (GroundBelow(LegFrom, StartAim))
				{
					StartBase = StartAim.Location;
				}
				else
				{
					StartAim = MakePointHit(LegFrom, nullptr, FVector::UpVector);
				}
				FHitResult EndAim;
				FVector EndBase = LegTo;
				if (LegToConn)
				{
					EndAim = ConnAim(LegToConn);
				}
				else if (GroundBelow(LegTo, EndAim))
				{
					EndBase = EndAim.Location;
				}
				else
				{
					EndAim = MakePointHit(LegTo, nullptr, FVector::UpVector);
				}
				const FHitResult StartHeight = HeightAim(StartBase, LegFrom.Z);
				const FHitResult EndHeight = HeightAim(EndBase, LegTo.Z);

				AFGHologram* H = AFGHologram::SpawnHologramFromRecipe(Recipe, Char ? (AActor*)Char : (AActor*)World->GetWorldSettings(), StartAim.Location, Char);
				if (!H)
				{
					Failure = FString::Printf(TEXT("\"error\":\"line hologram spawn failed for recipe %s\""), *Recipe->GetName());
					break;
				}
				ApplyMode(H);
				bool bStartForced = false;
				bool bEndForced = false;
				bool bPlaced = false;
				// Which aim each step took: the first that the game accepted.
				const TCHAR* StartAimUsed = LegFromConn ? TEXT("connector") : TEXT("surface");
				const TCHAR* StartHeightAimUsed = TEXT("level");
				const TCHAR* EndAimUsed = LegToConn ? TEXT("connector") : TEXT("surface");
				const TCHAR* EndHeightAimUsed = TEXT("level");
				if (AFGSplineHologram* SH = Cast<AFGSplineHologram>(H))
				{
					// Belts, pipes, hypertubes and tracks: each click answers the step the game is on.
					for (int32 Guard = 0; Guard < MaxSteps && !bPlaced; ++Guard)
					{
						int32 Clicked = -1;
						switch (SH->GetCurrentBuildStep())
						{
						// A free end that the game will not take from the surface below its point is
						// aimed at the same spot as a bare point, then at the point asked; a height
						// that the level aim does not set is aimed at the point asked.
						case ESplineHologramBuildStep::SHBS_FindStart:
							Clicked = Click(H, StartAim, [] {});
							if (Clicked == -1 && !LegFromConn)
							{
								StartAimUsed = TEXT("surfacePoint");
								Clicked = Click(H, MakePointHit(StartAim.Location, nullptr, FVector::UpVector), [] {});
							}
							if (Clicked == -1 && !LegFromConn)
							{
								StartAimUsed = TEXT("askedPoint");
								Clicked = Click(H, MakePointHit(LegFrom, nullptr, FVector::UpVector), [] {});
							}
							break;
						case ESplineHologramBuildStep::SHBS_AdjustStartingPole:
							Clicked = Click(H, StartHeight, [&] { HoldHeight(H, 0, StartHeight, LegFrom.Z, bStartForced); });
							if (Clicked == -1)
							{
								StartHeightAimUsed = TEXT("askedPoint");
								Clicked = Click(H, MakePointHit(LegFrom, nullptr, FVector::UpVector), [&] { HoldHeight(H, 0, StartHeight, LegFrom.Z, bStartForced); });
							}
							break;
						case ESplineHologramBuildStep::SHBS_PlacePoleOrSnapEnding:
							Clicked = Click(H, EndAim, [] {});
							if (Clicked == -1 && !LegToConn)
							{
								EndAimUsed = TEXT("surfacePoint");
								Clicked = Click(H, MakePointHit(EndAim.Location, nullptr, FVector::UpVector), [] {});
							}
							if (Clicked == -1 && !LegToConn)
							{
								EndAimUsed = TEXT("askedPoint");
								Clicked = Click(H, MakePointHit(LegTo, nullptr, FVector::UpVector), [] {});
							}
							break;
						default:
							Clicked = Click(H, EndHeight, [&] { HoldHeight(H, 1, EndHeight, LegTo.Z, bEndForced); });
							if (Clicked == -1)
							{
								EndHeightAimUsed = TEXT("askedPoint");
								Clicked = Click(H, MakePointHit(LegTo, nullptr, FVector::UpVector), [&] { HoldHeight(H, 1, EndHeight, LegTo.Z, bEndForced); });
							}
							break;
						}
						if (Clicked == 1)
						{
							bPlaced = true;
						}
						else if (Clicked == -1)
						{
							break;
						}
					}
				}
				else if (Stops.Num() > 1)
				{
					H->Destroy();
					Failure = FString::Printf(TEXT("\"error\":\"via points need a belt, pipe, hypertube or track: %s is placed in one piece\""), *ProductName);
					break;
				}
				else
				{
					// Lifts: a press at the bottom fixes it, the hologram then follows the aim at the
					// top (a connector, or the point asked) for its height, and the next press places
					// it. A quick release, DoMultiStepPlacement(true), places the game's default 4 m
					// lift on the first click. When the point aim leaves a free top's height more than
					// half a metre off, the top is aimed with a level ray at the height asked.
					AFGConveyorLiftHologram* LH = Cast<AFGConveyorLiftHologram>(H);
					const FHitResult PointTop = LegToConn ? EndAim : MakePointHit(LegTo, nullptr, FVector::UpVector);
					const FHitResult LevelTop = HeightAim(StartBase, LegTo.Z);
					const double FromZ = LegFromConn ? LegFromConn->GetComponentLocation().Z : LegFrom.Z;
					const double WantHeight = FMath::Abs(LegTo.Z - FromZ);
					auto PressAt = [&](const FHitResult& Aim) -> bool
					{
						for (int32 t = 0; t < 8; ++t)
						{
							H->UpdateHologramPlacement(Aim);
							HoloTickWithChildren(H);
						}
						if (HoloOnlySoftReasons(H))
						{
							H->ResetConstructDisqualifiers();
						}
						else if (bForce)
						{
							ForcePast(H, ClickForced);
						}
						return H->DoMultiStepPlacement(false);
					};
					if (PressAt(StartAim))
					{
						bPlaced = true;
					}
					else
					{
						// Fixed, the bottom stays put while the aim moves to the top.
						const FVector Bottom = H->GetActorLocation();
						H->UpdateHologramPlacement(PointTop);
						HoloTickWithChildren(H);
						if (FVector::Dist(H->GetActorLocation(), Bottom) > 50.0)
						{
							LiftNote = TEXT(",\"liftBottom\":\"the press did not fix it\"");
						}
						else
						{
							bool bLevel = false;
							for (int32 i = 0; i < MaxSteps && !bPlaced; ++i)
							{
								const FHitResult& Top = bLevel ? LevelTop : PointTop;
								H->UpdateHologramPlacement(Top);
								HoloTickWithChildren(H);
								if (!LegToConn && LH && !bLevel && FMath::Abs(LH->GetHeight() - WantHeight) > 50.0)
								{
									bLevel = true;
									continue;
								}
								bPlaced = PressAt(Top);
							}
						}
					}
					if (LH)
					{
						LiftNote += FString::Printf(TEXT(",\"liftHeightM\":%.2f,\"liftHeightAskedM\":%.2f"), LH->GetHeight() / 100.0, WantHeight / 100.0);
					}
				}
				if (!bPlaced)
				{
					const FString Dq = HoloDisqualifierText(H);
					const TCHAR* Step = StepName(H);
					H->Destroy();
					Failure = FString::Printf(TEXT("\"error\":\"line placement did not complete\",\"kind\":\"%s\",\"leg\":%d,\"stuckAt\":\"%s\",\"reasons\":\"%s\",\"aims\":{\"start\":\"%s\",\"startHeight\":\"%s\",\"end\":\"%s\",\"endHeight\":\"%s\"}%s"),
						LineKindName(Kind), Leg, Step, *Dq, StartAimUsed, StartHeightAimUsed, EndAimUsed, EndHeightAimUsed, *LiftNote);
					break;
				}

				FVector EndPoint = LegTo;
				LineSplineEnd(H, EndPoint);
				const FString PathJson = BeltPathJson(H);
				FString LegResult = FinishHoloBuild(H, World, TEXT("build_line"), bDry, bForce);
				const bool bBuilt = LegResult.StartsWith(TEXT("{\"built\""));
				const bool bValidDry = LegResult.StartsWith(TEXT("{\"dryRun\":true,\"valid\":true"));
				if (LegResult.EndsWith(TEXT("}")) && (bBuilt || LegResult.StartsWith(TEXT("{\"dryRun\""))))
				{
					const FString FromNow = !bBuilt ? TEXT("null") : IsValid(LegFromConn) ? (LineConnIsConnected(LegFromConn) ? TEXT("true") : TEXT("false")) : TEXT("null");
					const FString ToNow = !bBuilt ? TEXT("null") : IsValid(LegToConn) ? (LineConnIsConnected(LegToConn) ? TEXT("true") : TEXT("false")) : TEXT("null");
					LegResult = LegResult.LeftChop(1) + FString::Printf(TEXT(",\"product\":\"%s\",\"kind\":\"%s\",\"from\":%s,\"to\":%s,\"connectedAfter\":{\"from\":%s,\"to\":%s},\"supportHeightSet\":{\"start\":%s,\"end\":%s},\"aims\":{\"start\":\"%s\",\"startHeight\":\"%s\",\"end\":\"%s\",\"endHeight\":\"%s\"},\"path\":%s%s}"),
						*ProductName, LineKindName(Kind), LegFromInfo.IsEmpty() ? TEXT("null") : *LegFromInfo, LegToInfo.IsEmpty() ? TEXT("null") : *LegToInfo, *FromNow, *ToNow,
						bStartForced ? TEXT("true") : TEXT("false"), bEndForced ? TEXT("true") : TEXT("false"),
						StartAimUsed, StartHeightAimUsed, EndAimUsed, EndHeightAimUsed, *PathJson,
						*((ModeNote.IsEmpty() ? FString() : FString::Printf(TEXT(",\"mode\":\"%s\""), *ModeNote)) + LiftNote
							+ (ClickForced.Num() ? FString::Printf(TEXT(",\"forcedAtClicks\":\"%s\""), *FString::Join(ClickForced, TEXT("; "))) : FString())));
				}
				Legs.Add(LegResult);
				if (!(bBuilt || bValidDry))
				{
					bAllOk = false;
					if (!bDry)
					{
						break;
					}
				}
				// The next leg starts on this one's end: snapped to it when it was built.
				LegFrom = LegTo;
				LegFromConn = nullptr;
				LegFromInfo.Empty();
				if (bBuilt && LineClass)
				{
					LegFromConn = LineFindFreeEnd(World, EndPoint, 150.0, LineClass, LegFromInfo);
				}
			}

			if (Stops.Num() == 1)
			{
				Result = Legs.Num() == 1 ? Legs[0] : TEXT("{") + Failure + TEXT("}");
				return;
			}
			const bool bComplete = Failure.IsEmpty() && bAllOk && Legs.Num() == Stops.Num();
			Result = FString::Printf(TEXT("{\"product\":\"%s\",\"kind\":\"%s\",\"complete\":%s,\"legsPlanned\":%d,\"legs\":[%s]%s}"),
				*ProductName, LineKindName(Kind), bComplete ? TEXT("true") : TEXT("false"), Stops.Num(), *FString::Join(Legs, TEXT(",")),
				Failure.IsEmpty() ? TEXT("") : *(TEXT(",") + Failure));
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	UFGPowerConnectionComponent* FindPowerConnectorNear(UWorld* World, const FVector& P, double RadiusUU, FString& OutInfo)
	{
		UFGPowerConnectionComponent* Best = nullptr;
		float BestDist = 1e30f;
		auto Consider = [&](AActor* Actor)
		{
			TArray<UFGPowerConnectionComponent*> Comps;
			Actor->GetComponents<UFGPowerConnectionComponent>(Comps);
			for (UFGPowerConnectionComponent* C : Comps)
			{
				const float D = FVector::Dist(C->GetComponentLocation(), P);
				if (D > RadiusUU || D >= BestDist) continue;
				Best = C;
				BestDist = D;
			}
		};
		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			if (!IsValid(*It) || !(*It)->IsValidLowLevelFast(true)) continue;
			Consider(*It);
		}
		// A crash site's pod takes power too, and is no buildable.
		for (TActorIterator<AFGDropPod> It(World); It; ++It)
		{
			Consider(*It);
		}
		if (Best)
		{
			AActor* Owner = Best->GetOwner();
			OutInfo = FString::Printf(TEXT("{\"class\":\"%s\",\"distance_m\":%.1f}"),
				Owner ? *Owner->GetClass()->GetName() : TEXT("?"), BestDist / 100.0);
		}
		return Best;
	}

	FMcpToolResult ToolWire(const TSharedPtr<FJsonObject>& Args)
	{
		double AX = 0, AY = 0, AZ = 0, BX = 0, BY = 0, BZ = 0, RA = 12.0, RB = 12.0;
		if (!Args->TryGetNumberField(TEXT("x1"), AX) || !Args->TryGetNumberField(TEXT("y1"), AY) || !Args->TryGetNumberField(TEXT("z1"), AZ) ||
			!Args->TryGetNumberField(TEXT("x2"), BX) || !Args->TryGetNumberField(TEXT("y2"), BY) || !Args->TryGetNumberField(TEXT("z2"), BZ))
			return {true, TEXT("{\"error\":\"x1,y1,z1,x2,y2,z2 (meters) required\"}")};
		Args->TryGetNumberField(TEXT("r1"), RA);
		Args->TryGetNumberField(TEXT("r2"), RB);

		UWorld* World = GetGameWorld();
		if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
		FString Result;
		RunOnGameThread([&World, AX, AY, AZ, BX, BY, BZ, RA, RB, &Result]()
		{
			const FVector A(AX * 100.0, AY * 100.0, AZ * 100.0);
			const FVector B(BX * 100.0, BY * 100.0, BZ * 100.0);

			auto CircuitOf = [](UFGPowerConnectionComponent* C) -> UObject*
			{
				UObject* Circ = nullptr;
				if (UFunction* F = C->FindFunctionChecked(FName(TEXT("GetPowerCircuit")))) C->ProcessEvent(F, &Circ);
				return Circ;
			};

			FString AInfo, BInfo;
			UFGPowerConnectionComponent* CompA = FindPowerConnectorNear(World, A, RA * 100.0, AInfo);
			UFGPowerConnectionComponent* CompB = FindPowerConnectorNear(World, B, RB * 100.0, BInfo);
			if (!CompA || !CompB)
			{
				Result = FString::Printf(TEXT("{\"error\":\"power connector not found\",\"a\":%s,\"b\":%s}"),
					CompA ? *AInfo : TEXT("null"), CompB ? *BInfo : TEXT("null"));
				return;
			}
			// Two ends can share a circuit through other poles, so only a wire between these two counts.
			TArray<UFGCircuitConnectionComponent*> Wired;
			CompA->GetConnections(Wired);
			if (Wired.Contains(CompB))
			{
				Result = FString::Printf(TEXT("{\"alreadyConnected\":true,\"a\":%s,\"b\":%s}"), *AInfo, *BInfo);
				return;
			}

			// Wires have no build-menu recipe: vanilla constructs Build_PowerLine and calls
			// its native Connect() between the two circuit connection components. Do exactly
			// that (the wire hologram path needs real physics snaps we cannot fake reliably).
			TArray<FString> NearW;
			UClass* WireCls = FindClassByPattern(AFGBuildableWire::StaticClass(), TEXT("PowerLine"), NearW);
			if (!WireCls)
			{
				// No wire instance ever built in this save -> class not loaded. Force-load
				// the vanilla blueprint (path from save-format docs).
				WireCls = StaticLoadClass(AFGBuildableWire::StaticClass(), nullptr,
					TEXT("/Game/FactoryGame/Buildable/Factory/PowerLine/Build_PowerLine.Build_PowerLine_C"));
			}
			if (!WireCls)
			{
				Result = TEXT("{\"error\":\"wire class not found\"}");
				return;
			}

			const FVector P0 = CompA->GetComponentLocation();
			const FVector P1 = CompB->GetComponentLocation();
			FTransform WT;
			WT.SetTranslation((P0 + P1) * 0.5);
			WT.SetRotation((P1 - P0).GetSafeNormal().ToOrientationQuat());
			AFGBuildableWire* Wire = World->SpawnActorDeferred<AFGBuildableWire>(WireCls, WT, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
			if (!Wire)
			{
				Result = TEXT("{\"error\":\"wire spawn failed\"}");
				return;
			}
			UGameplayStatics::FinishSpawningActor(Wire, WT);
			const bool bConn = Wire->Connect(CompA, CompB);

			UObject* CircA2 = CircuitOf(CompA);
			UObject* CircB2 = CircuitOf(CompB);
			const bool bSame = CircA2 && (CircA2 == CircB2);
			const FVector WL = Wire->GetActorLocation();
			if (!bConn || !bSame)
			{
				// Clean up a dangling wire so we do not litter the world on failure.
				Wire->Destroy();
				Result = FString::Printf(TEXT("{\"error\":\"wire connect failed\",\"connect\":%s,\"sameCircuit\":%s,\"a\":%s,\"b\":%s}"),
					bConn ? TEXT("true") : TEXT("false"), bSame ? TEXT("true") : TEXT("false"), *AInfo, *BInfo);
				return;
			}
			Result = FString::Printf(TEXT("{\"built\":\"Build_PowerLine\",\"at\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f},\"sameCircuit\":true,\"a\":%s,\"b\":%s}"),
				WL.X / 100.0, WL.Y / 100.0, WL.Z / 100.0, *AInfo, *BInfo);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolPowerCheck(const TSharedPtr<FJsonObject>& Args)
	{
		double NX = 0, NY = 0, Radius = 80.0;
		if (!Args->TryGetNumberField(TEXT("near_x"), NX) || !Args->TryGetNumberField(TEXT("near_y"), NY))
			return FMcpToolResult{false, TEXT("{\"error\":\"near_x,near_y required\"}")};
		Args->TryGetNumberField(TEXT("radius_m"), Radius);
		bool bStartArg = false;
		Args->TryGetBoolField(TEXT("start"), bStartArg);
		int32 Limit = 30;
		Args->TryGetNumberField(TEXT("limit"), Limit);
		Limit = FMath::Clamp(Limit, 1, 1000);
		const double R2 = Radius * 100.0;
		UWorld* World = GetGameWorld();
		if (!World) return FMcpToolResult{false, TEXT("{\"error\":\"no active game world\"}")};
		FString Result;
		RunOnGameThread([&World, NX, NY, R2, bStartArg, Limit, &Result]()
		{
			FString Gens, Comps;
			const FVector2D Center(NX * 100.0, NY * 100.0);
			auto FlatDist = [&Center](const AActor* A) { return FVector2D::Distance(FVector2D(A->GetActorLocation()), Center); };
			auto SocketStr = [](AActor* A) -> FString
			{
				FString S;
				if (!A) return S;
				TArray<UFGPowerConnectionComponent*> PCs;
				A->GetComponents<UFGPowerConnectionComponent>(PCs);
				for (UFGPowerConnectionComponent* PC : PCs)
				{
					if (!PC) continue;
					const FVector PL = PC->GetComponentLocation();
					if (!S.IsEmpty()) S += TEXT(",");
					S += FString::Printf(TEXT("{\"px\":%.2f,\"py\":%.2f,\"pz\":%.2f}"), PL.X / 100.0, PL.Y / 100.0, PL.Z / 100.0);
				}
				return S;
			};
			// Nearest first, at most Limit of each kind; the totals count every one in range.
			TArray<TPair<double, AFGBuildableGenerator*>> GenFound;
			for (TActorIterator<AFGBuildableGenerator> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				const double D = FlatDist(*It);
				if (D <= R2) GenFound.Add({D, *It});
			}
			GenFound.Sort([](const TPair<double, AFGBuildableGenerator*>& A, const TPair<double, AFGBuildableGenerator*>& B) { return A.Key < B.Key; });
			TArray<TPair<double, UFGPowerInfoComponent*>> CompFound;
			for (TObjectIterator<UFGPowerInfoComponent> It; It; ++It)
			{
				UFGPowerInfoComponent* C = *It;
				if (!C || !IsValid(C) || C->IsValidLowLevelFast(true) == false) continue;
				AActor* Ow = C->GetOwner();
				if (!Ow || !IsValid(Ow) || Ow->GetWorld() != World) continue;
				const double D = FlatDist(Ow);
				if (D <= R2) CompFound.Add({D, C});
			}
			CompFound.Sort([](const TPair<double, UFGPowerInfoComponent*>& A, const TPair<double, UFGPowerInfoComponent*>& B) { return A.Key < B.Key; });
			for (int32 i = 0; i < GenFound.Num() && i < Limit; ++i)
			{
				AFGBuildableGenerator* G = GenFound[i].Value;
				const FVector L = G->GetActorLocation();
				bool bCan = false; float Cap = -1.f; bool bHasFuel = false; float FuelAmt = -1.f;
				if (UFunction* F = G->FindFunctionChecked(FName(TEXT("CanStartPowerProduction")))) G->ProcessEvent(F, &bCan);
				if (UFunction* F2 = G->FindFunctionChecked(FName(TEXT("GetPowerProductionCapacity")))) G->ProcessEvent(F2, &Cap);
				if (UFunction* F3 = G->FindFunctionChecked(FName(TEXT("HasFuel")))) G->ProcessEvent(F3, &bHasFuel);
				if (UFunction* F4 = G->FindFunctionChecked(FName(TEXT("GetFuelAmount")))) G->ProcessEvent(F4, &FuelAmt);
				if (bStartArg)
				{
					if (UFunction* F5 = G->FindFunctionChecked(FName(TEXT("Factory_StartPowerProduction")))) G->ProcessEvent(F5, nullptr);
				}
				FString CanStr = bCan ? FString(TEXT("true")) : FString(TEXT("false"));
				FString FuelStr = bHasFuel ? FString(TEXT("true")) : FString(TEXT("false"));
				if (!Gens.IsEmpty()) Gens += TEXT(",");
				Gens += FString::Printf(TEXT("{\"class\":\"%s\",\"x\":%.1f,\"y\":%.1f,\"canStart\":%s,\"capacity\":%.1f,\"hasFuel\":%s,\"fuelAmount\":%.1f,\"sockets\":[%s]}"),
					*G->GetClass()->GetName(), L.X / 100.0, L.Y / 100.0, *CanStr, Cap, *FuelStr, FuelAmt, *SocketStr(G));
			}
			for (int32 i = 0; i < CompFound.Num() && i < Limit; ++i)
			{
				UFGPowerInfoComponent* C = CompFound[i].Value;
				AActor* Ow = C->GetOwner();
				const FVector L = Ow->GetActorLocation();
				float Actual = -1.f, Target = -1.f;
				if (UFunction* F = C->FindFunctionChecked(FName(TEXT("GetActualConsumption")))) C->ProcessEvent(F, &Actual);
				if (UFunction* F2 = C->FindFunctionChecked(FName(TEXT("GetTargetConsumption")))) C->ProcessEvent(F2, &Target);
				UObject* Circ = nullptr;
				if (UFunction* F3 = C->FindFunctionChecked(FName(TEXT("GetPowerCircuit")))) C->ProcessEvent(F3, &Circ);
				if (!Comps.IsEmpty()) Comps += TEXT(",");
				Comps += FString::Printf(TEXT("{\"owner\":\"%s\",\"object\":\"%s\",\"x\":%.1f,\"y\":%.1f,\"distance_m\":%.1f,\"actual\":%.2f,\"target\":%.2f,\"net\":%s,\"hasPower\":%s,\"fuseTriggered\":%s,\"sockets\":[%s]}"),
					*Ow->GetClass()->GetName(), *Ow->GetPathName(), L.X / 100.0, L.Y / 100.0, CompFound[i].Key / 100.0, Actual, Target,
					Circ ? TEXT("true") : TEXT("false"), C->HasPower() ? TEXT("true") : TEXT("false"), C->IsFuseTriggered() ? TEXT("true") : TEXT("false"), *SocketStr(Ow));
			}
			Result = FString::Printf(TEXT("{\"totalGenerators\":%d,\"totalConsumers\":%d,\"generators\":[%s],\"powerConsumers\":[%s]}"),
				GenFound.Num(), CompFound.Num(), *Gens, *Comps);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolMachineStatus(const TSharedPtr<FJsonObject>& Args)
	{
		double NX = 0, NY = 0, NZ = 0;
		if (!Args->TryGetNumberField(TEXT("near_x"), NX) || !Args->TryGetNumberField(TEXT("near_y"), NY) || !Args->TryGetNumberField(TEXT("near_z"), NZ))
		{
			return {true, TEXT("{\"error\":\"near_x,near_y,near_z (meters) required\"}")};
		}
		double Radius = 50.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);
		FString ClassFilter;
		Args->TryGetStringField(TEXT("class"), ClassFilter);
		int32 Limit = 15;
		Args->TryGetNumberField(TEXT("limit"), Limit);
		Limit = FMath::Clamp(Limit, 1, 100);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, NX, NY, NZ, Radius, &ClassFilter, Limit, &Result]()
		{
			const FVector Center(NX * 100.0, NY * 100.0, NZ * 100.0);
			const FString F = LowerUnicode(ClassFilter);
			TArray<TSharedPtr<FJsonValue>> Machines;
			int32 Total = 0;
			for (TActorIterator<AFGBuildableFactory> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				AFGBuildableFactory* M = *It;
				if (!M || !IsValid(M) || M->IsValidLowLevelFast(true) == false) continue;
				const FVector Loc = M->GetActorLocation();
				if (FVector::Dist(Loc, Center) > Radius * 100.0) continue;
				const FString Cls = M->GetClass()->GetName();
				if (!F.IsEmpty() && !LowerUnicode(Cls).Contains(F)) continue;
				++Total;
				if (Machines.Num() >= Limit) continue;

				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("class"), Cls);
				J->SetNumberField(TEXT("x"), Loc.X / 100.0);
				J->SetNumberField(TEXT("y"), Loc.Y / 100.0);
				J->SetNumberField(TEXT("z"), Loc.Z / 100.0);

				if (AFGBuildableManufacturer* Manu = Cast<AFGBuildableManufacturer>(M))
				{
					TSubclassOf<UFGRecipe> Recipe = Manu->GetCurrentRecipe();
					const UFGRecipe* RCDO = Recipe ? Recipe.GetDefaultObject() : nullptr;
					if (RCDO)
					{
						TArray<TSharedPtr<FJsonValue>> Prods;
						for (const FItemAmount& P : RCDO->GetProducts())
						{
							TSharedRef<FJsonObject> PJ = MakeShared<FJsonObject>();
							PJ->SetStringField(TEXT("item"), ItemName(P.ItemClass));
							PJ->SetNumberField(TEXT("perCycle"), P.Amount);
							Prods.Add(MakeShared<FJsonValueObject>(PJ));
						}
						J->SetArrayField(TEXT("recipeProducts"), Prods);
					}
					else
					{
						J->SetStringField(TEXT("recipeProducts"), TEXT("none"));
					}
				}

				TArray<TSharedPtr<FJsonValue>> Conns;
				TArray<UFGFactoryConnectionComponent*> CompArray;
				M->GetComponents<UFGFactoryConnectionComponent>(CompArray);
				for (UFGFactoryConnectionComponent* C : CompArray)
				{
					if (!C) continue;
					TSharedRef<FJsonObject> CJ = MakeShared<FJsonObject>();
					CJ->SetStringField(TEXT("dir"), C->GetDirection() == EFactoryConnectionDirection::FCD_INPUT ? TEXT("in") : TEXT("out"));
			CJ->SetNumberField(TEXT("cx"), C->GetComponentLocation().X / 100.0);
			CJ->SetNumberField(TEXT("cy"), C->GetComponentLocation().Y / 100.0);
			CJ->SetNumberField(TEXT("cz"), C->GetComponentLocation().Z / 100.0);
					CJ->SetBoolField(TEXT("connected"), C->IsConnected());
					if (C->GetDirection() == EFactoryConnectionDirection::FCD_OUTPUT)
					{
						TArray<FInventoryItem> Peeked;
						if (C->Factory_PeekOutput(Peeked) && Peeked.Num() > 0)
						{
							CJ->SetStringField(TEXT("carries"), ItemName(Peeked[0].GetItemClass()));
						}
					}
					Conns.Add(MakeShared<FJsonValueObject>(CJ));
				}
				J->SetArrayField(TEXT("connections"), Conns);

				TArray<TSharedPtr<FJsonValue>> Power;
				TArray<UFGPowerConnectionComponent*> PComps;
				M->GetComponents<UFGPowerConnectionComponent>(PComps);
				for (UFGPowerConnectionComponent* PC : PComps)
				{
					if (!PC) continue;
					TSharedRef<FJsonObject> PJ = MakeShared<FJsonObject>();
					const FVector PL = PC->GetComponentLocation();
					PJ->SetNumberField(TEXT("px"), PL.X / 100.0);
					PJ->SetNumberField(TEXT("py"), PL.Y / 100.0);
					PJ->SetNumberField(TEXT("pz"), PL.Z / 100.0);
					Power.Add(MakeShared<FJsonValueObject>(PJ));
				}
				J->SetArrayField(TEXT("powerSockets"), Power);
				Machines.Add(MakeShared<FJsonValueObject>(J));
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalMachines"), Total);
			Root->SetArrayField(TEXT("machines"), Machines);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolConstructTest(const TSharedPtr<FJsonObject>& Args)
	{
		FString Query;
		if (!Args->TryGetStringField(TEXT("query"), Query) || Query.IsEmpty())
			return {true, TEXT("{\"error\":\"query required\"}")};
		double X = 0, Y = 0, Z = 0;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
			return {true, TEXT("{\"error\":\"x,y,z required\"}")};

		UWorld* World = GetGameWorld();
		if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
		FString Result;
		RunOnGameThread([&World, &Query, X, Y, Z, &Result]()
		{
			TSubclassOf<UFGRecipe> Recipe = nullptr;
			FString ProductName;
			TArray<FString> Near;
			if (!ResolveBuildRecipe(Query, Recipe, ProductName, Near))
			{
				Result = TEXT("{\"error\":\"no recipe\"}");
				return;
			}
			APlayerController* PC = World->GetFirstPlayerController();
			AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
			const FVector Target(X * 100.0, Y * 100.0, Z * 100.0);
			AFGHologram* H = AFGHologram::SpawnHologramFromRecipe(Recipe, Char ? (AActor*)Char : (AActor*)World->GetWorldSettings(), Target, Char);
			if (!H) { Result = TEXT("{\"error\":\"holo spawn failed\"}"); return; }

			FHitResult PlaceHit;
			FCollisionQueryParams Params(FName(TEXT("McpCtTrace")));
			bool bReal = World->LineTraceSingleByChannel(PlaceHit, Target + FVector(0, 0, 3000.0), Target - FVector(0, 0, 5000.0), ECC_Visibility, Params);
			H->UpdateHologramPlacement(bReal ? PlaceHit : MakePointHit(Target, nullptr, FVector::UpVector));

			const bool bCanBefore = H->CanConstruct();
			TArray<TSubclassOf<UFGConstructDisqualifier>> Dq;
			H->GetConstructDisqualifiers(Dq);
			FString DqList;
			for (auto& D : Dq) { if (!D) continue; const UFGConstructDisqualifier* C = D->GetDefaultObject<UFGConstructDisqualifier>(); DqList += D->GetName() + (C && CastField<FBoolProperty>(C->GetClass()->FindPropertyByName(FName(TEXT("mIsSoftDisqualifier")))) ? TEXT("") : TEXT("")); DqList += TEXT(";"); }

			H->ResetConstructDisqualifiers();
			H->SetPlacementMaterialState(EHologramMaterialState::HMS_OK);
			const bool bCanAfter = H->CanConstruct();

			AActor* Built = nullptr;
			FString Err;
			TArray<AActor*> Children;
			// Wrap: Construct may assert/crash if truly invalid; we accept the risk deliberately (throwaway test).
			if (AFGBuildableHologram* BH = Cast<AFGBuildableHologram>(H))
				Built = BH->Construct(Children, FNetConstructionID());
			else
				Built = H->Construct(Children, FNetConstructionID());
			H->Destroy();
			if (Built)
			{
				const FVector L = Built->GetActorLocation();
				Result = FString::Printf(TEXT("{\"constructed\":\"%s\",\"at\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f},\"canBefore\":%s,\"canAfterReset\":%s,\"dqWas\":\"%s\"}"),
					*Built->GetClass()->GetName(), L.X / 100.0, L.Y / 100.0, L.Z / 100.0,
					bCanBefore ? TEXT("true") : TEXT("false"), bCanAfter ? TEXT("true") : TEXT("false"), *DqList);
			}
			else
			{
				Result = FString::Printf(TEXT("{\"constructed\":null,\"canBefore\":%s,\"canAfterReset\":%s,\"dqWas\":\"%s\"}"),
					bCanBefore ? TEXT("true") : TEXT("false"), bCanAfter ? TEXT("true") : TEXT("false"), *DqList);
			}
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	// Convert lightweight (instanced) buildables - foundations especially - into
	// real registered actors within a radius, using the game's own converter
	// subsystem (same mechanism that triggers when a player walks up to them).
	FMcpToolResult ToolLightweightConvert(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0, Z = 0, R = 15;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
		{
			return {true, TEXT("{\"error\":\"arguments x,y,z (meters) required\"}")};
		}
		Args->TryGetNumberField(TEXT("radius_m"), R);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}

		FString Result;
		RunOnGameThread([&World, X, Y, Z, R, &Result]()
		{
			AFGLightweightBuildableSubsystem* LW = AFGLightweightBuildableSubsystem::Get(World);
			if (!LW)
			{
				Result = TEXT("{\"error\":\"no lightweight subsystem\"}");
				return;
			}
			const FVector Target(X * 100.0, Y * 100.0, Z * 100.0);
			AActor* A = LW->AddInstanceConverterInstigator((float)(R * 100.0), nullptr, FTransform(Target));
			Result = A ? TEXT("{\"converter\":true}") : TEXT("{\"error\":\"converter not added\"}");
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	// List lightweight (instanced) buildables - foundations/walls/etc stored without actors.
	FMcpToolResult ToolLightweightList(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0, Z = 0, R = 50;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y))
		{
			return {true, TEXT("{\"error\":\"arguments x,y required\"}")};
		}
		Args->TryGetNumberField(TEXT("z"), Z);
		Args->TryGetNumberField(TEXT("radius_m"), R);
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, X, Y, Z, R, &Result]()
		{
			AFGLightweightBuildableSubsystem* LW = AFGLightweightBuildableSubsystem::Get(World);
			if (!LW)
			{
				Result = TEXT("{\"error\":\"no lightweight subsystem\"}");
				return;
			}
			const FVector Target(X * 100.0, Y * 100.0, Z * 100.0);
			const double R2 = R * 100.0 * (R * 100.0);
			FString Items;
			int32 Total = 0;
			for (const auto& Kv : LW->GetAllLightweightBuildableInstances())
			{
				const FString Cls = Kv.Key ? Kv.Key->GetName() : TEXT("?");
				for (int32 i = 0; i < Kv.Value.Num(); ++i)
				{
					const FRuntimeBuildableInstanceData& D = Kv.Value[i];
					if (!D.BuiltWithRecipe) continue;
					const FVector L = D.Transform.GetTranslation();
					if (FVector::DistSquared(L, Target) > R2) continue;
					++Total;
					const FRotator Rot = D.Transform.Rotator();
					if (Items.Len() > 0) Items += TEXT(",");
					Items += FString::Printf(TEXT("{\"cls\":\"%s\",\"idx\":%d,\"x\":%.1f,\"y\":%.1f,\"z\":%.1f,\"yaw\":%.0f}"),
						*Cls, i, L.X / 100.0, L.Y / 100.0, L.Z / 100.0, Rot.Yaw);
				}
			}
			Result = FString::Printf(TEXT("{\"total\":%d,\"items\":[%s]}"), Total, *Items);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	// Removes lightweight buildables (foundations, walls, catwalks, pillars: the pieces the game
	// keeps as instances, not actors) near a point the way a player's dismantle does: the piece
	// leaves the world, look and collision, and its refund goes to the player (crate for the rest).
	FMcpToolResult ToolLightweightRemove(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0, Z = 0, R = 50;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y))
		{
			return {true, TEXT("{\"error\":\"arguments x,y required\"}")};
		}
		const bool bHasZ = Args->TryGetNumberField(TEXT("z"), Z);
		Args->TryGetNumberField(TEXT("radius_m"), R);
		FString NameFilter;
		Args->TryGetStringField(TEXT("name"), NameFilter);
		bool bApply = true;
		Args->TryGetBoolField(TEXT("apply"), bApply);
		bool bRefund = true;
		Args->TryGetBoolField(TEXT("refund"), bRefund);
		int32 Limit = 1000;
		Args->TryGetNumberField(TEXT("limit"), Limit);
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, X, Y, Z, bHasZ, R, &NameFilter, bApply, bRefund, Limit, &Result]()
		{
			AFGLightweightBuildableSubsystem* LW = AFGLightweightBuildableSubsystem::Get(World);
			if (!LW)
			{
				Result = TEXT("{\"error\":\"no lightweight subsystem\"}");
				return;
			}
			const FVector Target(X * 100.0, Y * 100.0, Z * 100.0);
			TArray<FLightweightBuildableInstanceRef> Refs;
			for (const auto& Kv : LW->GetAllLightweightBuildableInstances())
			{
				if (!Kv.Key || (!NameFilter.IsEmpty() && !Kv.Key->GetName().Contains(NameFilter, ESearchCase::IgnoreCase)))
				{
					continue;
				}
				for (int32 i = 0; i < Kv.Value.Num() && Refs.Num() < Limit; ++i)
				{
					const FRuntimeBuildableInstanceData& D = Kv.Value[i];
					if (!D.BuiltWithRecipe)
					{
						continue;
					}
					const FVector L = D.Transform.GetTranslation();
					const double Dist = bHasZ ? FVector::Dist(L, Target) : FVector::Dist2D(L, Target);
					if (Dist > R * 100.0)
					{
						continue;
					}
					FLightweightBuildableInstanceRef& Ref = Refs.AddDefaulted_GetRef();
					Ref.Initialize(LW, Kv.Key, i);
				}
			}

			TArray<TSharedPtr<FJsonValue>> Pieces;
			TArray<FInventoryStack> Refund;
			int32 Removed = 0;
			for (FLightweightBuildableInstanceRef& Ref : Refs)
			{
				if (!Ref.IsValid())
				{
					continue;
				}
				const FVector L = Ref.GetBuildableTransform().GetTranslation();
				TArray<FInventoryStack> Part;
				if (const AFGBuildable* Cdo = Ref.GetBuildableClass() ? Ref.GetBuildableClass()->GetDefaultObject<AFGBuildable>() : nullptr)
				{
					const FFGDynamicStruct* TypeData = Ref.GetTypeSpecificData();
					Cdo->GetLightweightBuildableDismantleRefundReturns(World, Ref.GetBuiltWithRecipe(), TypeData ? *TypeData : FFGDynamicStruct(), Part);
				}
				const bool bRemoved = bApply && Ref.Remove();
				if (bRemoved)
				{
					++Removed;
					Refund.Append(Part);
				}
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("class"), Ref.GetBuildableClass() ? Ref.GetBuildableClass()->GetName() : TEXT("?"));
				J->SetNumberField(TEXT("x"), L.X / 100.0);
				J->SetNumberField(TEXT("y"), L.Y / 100.0);
				J->SetNumberField(TEXT("z"), L.Z / 100.0);
				J->SetBoolField(TEXT("removed"), bRemoved);
				J->SetArrayField(TEXT("refund"), StacksToJson(Part));
				Pieces.Add(MakeShared<FJsonValueObject>(J));
			}

			int32 ToPlayer = 0;
			int32 ToCrate = 0;
			if (bRefund && Refund.Num() > 0)
			{
				GiveRefund(World, Refund, Target, {}, ToPlayer, ToCrate);
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetBoolField(TEXT("apply"), bApply);
			Root->SetNumberField(TEXT("matched"), Refs.Num());
			Root->SetNumberField(TEXT("removed"), Removed);
			Root->SetNumberField(TEXT("refundedToPlayer"), ToPlayer);
			Root->SetNumberField(TEXT("refundedToCrate"), ToCrate);
			Root->SetArrayField(TEXT("pieces"), Pieces);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolTeleportPlayer(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0, Z = 0;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
		{
			return {true, TEXT("{\"error\":\"arguments x,y,z (meters) required\"}")};
		}

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}

		// Optional view direction in degrees: yaw 0 looks along +X, -90 along -Y (north);
		// pitch is positive upward.
		double Yaw = 0, Pitch = 0;
		const bool bYaw = Args->TryGetNumberField(TEXT("yaw"), Yaw);
		const bool bPitch = Args->TryGetNumberField(TEXT("pitch"), Pitch);

		FString Result;
		RunOnGameThread([&World, X, Y, Z, bYaw, Yaw, bPitch, Pitch, &Result]()
		{
			APlayerController* PC = World->GetFirstPlayerController();
			APawn* Pawn = PC ? PC->GetPawn() : nullptr;
			if (!Pawn)
			{
				Result = TEXT("{\"error\":\"no player pawn\"}");
				return;
			}
			const FVector Target(X * 100.0, Y * 100.0, Z * 100.0);
			FHitResult Hit;
			const bool bOk = Pawn->K2_SetActorLocation(Target, false, Hit, true);

			// A move carries no fall speed with it, so repeated moves to hold a viewpoint in
			// the air never build up a hard landing.
			if (ACharacter* Character = Cast<ACharacter>(Pawn))
			{
				if (UCharacterMovementComponent* Movement = Character->GetCharacterMovement())
				{
					Movement->Velocity = FVector::ZeroVector;
				}
			}

			if (bYaw || bPitch)
			{
				FRotator View = PC->GetControlRotation();
				if (bYaw)
				{
					View.Yaw = Yaw;
				}
				if (bPitch)
				{
					View.Pitch = Pitch;
				}
				View.Roll = 0.0;
				PC->SetControlRotation(View);
			}

			Result = bOk ? TEXT("{\"ok\":true}") : TEXT("{\"error\":\"move blocked\"}");
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}
}

// The recipe that builds a buildable class, preferring a build-menu recipe over a built-in part's.
TSubclassOf<UFGRecipe> RecipeForBuildable(UClass* BuildableClass)
{
	TSubclassOf<UFGRecipe> Integrated = nullptr;
	for (TObjectIterator<UClass> It; It; ++It)
	{
		UClass* RClass = *It;
		if (!RClass || !RClass->IsChildOf(UFGRecipe::StaticClass()) || RClass == UFGRecipe::StaticClass()) continue;
		if (RClass->HasAnyClassFlags(EClassFlags::CLASS_Abstract | EClassFlags::CLASS_Deprecated)) continue;
		const UFGRecipe* CDO = RClass->GetDefaultObject<UFGRecipe>();
		if (!CDO) continue;
		for (const FItemAmount& P : CDO->GetProducts())
		{
			UClass* PCls = P.ItemClass;
			if (!PCls || !PCls->IsChildOf(UFGBuildingDescriptor::StaticClass())) continue;
			if (UFGBuildingDescriptor::GetBuildableClass(TSubclassOf<UFGBuildingDescriptor>(PCls)) != BuildableClass) continue;
			if (PCls->GetName().Contains(TEXT("integrated"), ESearchCase::IgnoreCase))
			{
				if (!Integrated) Integrated = RClass;
				continue;
			}
			return RClass;
		}
	}
	return Integrated;
}

FMcpToolResult ToolSpawnBuildable(const TSharedPtr<FJsonObject>& Args)
{
	FString Query;
	if (!Args->TryGetStringField(TEXT("query"), Query) || Query.IsEmpty())
		return {true, TEXT("{\"error\":\"query (class name substring, e.g. Build_Hub_C) required\"}")};
	double X = 0, Y = 0, Z = 0, Yaw = 0;
	Args->TryGetNumberField(TEXT("x"), X);
	Args->TryGetNumberField(TEXT("y"), Y);
	Args->TryGetNumberField(TEXT("z"), Z);
	Args->TryGetNumberField(TEXT("yaw"), Yaw);
	bool bCharge = false;
	Args->TryGetBoolField(TEXT("charge"), bCharge);

	UWorld* World = GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
	FString Result;
	RunOnGameThread([&World, Query, X, Y, Z, Yaw, bCharge, &Result]()
	{
		TArray<FString> Near;
		UClass* Cls = FindClassByPattern(AFGBuildable::StaticClass(), Query, Near);
		if (!Cls)
		{
			FString NearJ;
			for (int32 i = 0; i < Near.Num(); ++i)
			{
				if (i) NearJ += TEXT(",");
				NearJ += FString::Printf(TEXT("\"%s\""), *Near[i]);
			}
			Result = FString::Printf(TEXT("{\"error\":\"buildable class not found for '%s'\",\"near\":[%s]}"), *Query, *NearJ);
			return;
		}
		// charge: take the build cost from the player's inventory first and record the recipe on
		// the building, so a later dismantle refunds it like a player-built one.
		TSubclassOf<UFGRecipe> Recipe = nullptr;
		FString CostJson = TEXT("null");
		if (bCharge)
		{
			Recipe = RecipeForBuildable(Cls);
			if (!Recipe)
			{
				Result = FString::Printf(TEXT("{\"error\":\"no recipe builds %s, so it has no cost to charge\"}"), *Cls->GetName());
				return;
			}
			APlayerController* PC = World->GetFirstPlayerController();
			AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
			UFGInventoryComponent* Inv = Char ? Char->GetInventory() : nullptr;
			if (!Inv)
			{
				Result = TEXT("{\"error\":\"no player inventory to charge\"}");
				return;
			}
			const TArray<FItemAmount> Cost = UFGRecipe::GetIngredients(World, Recipe);
			FString Short;
			CostJson = TEXT("[");
			for (int32 i = 0; i < Cost.Num(); ++i)
			{
				const int32 Have = Inv->GetNumItems(Cost[i].ItemClass);
				CostJson += FString::Printf(TEXT("%s{\"item\":\"%s\",\"amount\":%d,\"had\":%d}"), i ? TEXT(",") : TEXT(""),
					*ItemName(Cost[i].ItemClass), Cost[i].Amount, Have);
				if (Have < Cost[i].Amount)
				{
					Short += FString::Printf(TEXT("%s%s"), Short.IsEmpty() ? TEXT("") : TEXT(", "), *ItemName(Cost[i].ItemClass));
				}
			}
			CostJson += TEXT("]");
			if (!Short.IsEmpty())
			{
				Result = FString::Printf(TEXT("{\"error\":\"not enough in the player's inventory: %s\",\"cost\":%s}"), *Short, *CostJson);
				return;
			}
			for (const FItemAmount& C : Cost)
			{
				Inv->Remove(C.ItemClass, C.Amount);
			}
		}
		FTransform T(FRotator(0.0, Yaw, 0.0), FVector(X * 100.0, Y * 100.0, Z * 100.0));
		AFGBuildableSubsystem* BS = AFGBuildableSubsystem::Get(World);
		AFGBuildable* B = nullptr;
		if (BS)
		{
			B = BS->BeginSpawnBuildable(Cls, T);
			if (B)
			{
				if (Recipe) B->SetBuiltWithRecipe(Recipe);
				UGameplayStatics::FinishSpawningActor(B, T);
			}
		}
		if (!B)
		{
			B = World->SpawnActorDeferred<AFGBuildable>(Cls, T, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
			if (B)
			{
				if (Recipe) B->SetBuiltWithRecipe(Recipe);
				UGameplayStatics::FinishSpawningActor(B, T);
			}
		}
		if (!B)
		{
			int32 ToPlayer = 0, ToCrate = 0;
			if (Recipe)
			{
				TArray<FInventoryStack> Back;
				for (const FItemAmount& C : UFGRecipe::GetIngredients(World, Recipe)) Back.Add(FInventoryStack(C.Amount, C.ItemClass));
				GiveRefund(World, Back, T.GetLocation(), {}, ToPlayer, ToCrate);
			}
			Result = FString::Printf(TEXT("{\"error\":\"the game did not spawn %s\",\"costReturned\":%s}"), *Cls->GetName(), Recipe ? TEXT("true") : TEXT("false"));
			return;
		}
		const FVector L = B->GetActorLocation();
		Result = FString::Printf(TEXT("{\"spawned\":\"%s\",\"at\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f},\"root\":%s,\"charged\":%s,\"recipe\":%s}"),
			*B->GetClass()->GetName(), L.X / 100.0, L.Y / 100.0, L.Z / 100.0,
			B->GetRootComponent() ? TEXT("true") : TEXT("false"), *CostJson,
			Recipe ? *FString::Printf(TEXT("\"%s\""), *Recipe->GetName()) : TEXT("null"));
	});
	return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
}

FMcpToolResult ToolMoveBuildable(const TSharedPtr<FJsonObject>& Args)
{
	FString NameFilter;
	if (!Args->TryGetStringField(TEXT("name"), NameFilter) || NameFilter.IsEmpty())
		return {true, TEXT("{\"error\":\"name filter required\"}")};
	double NX = 0, NY = 0, NZ = 0, X = 0, Y = 0, Z = 0;
	Args->TryGetNumberField(TEXT("near_x"), NX);
	Args->TryGetNumberField(TEXT("near_y"), NY);
	Args->TryGetNumberField(TEXT("near_z"), NZ);
	double Radius = 500.0;
	Args->TryGetNumberField(TEXT("radius_m"), Radius);
	bool bDestroy = false;
	Args->TryGetBoolField(TEXT("destroy"), bDestroy);
	if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
		return {true, TEXT("{\"error\":\"target x,y,z required\"}")};
	UWorld* World = GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
	FString Result;
	RunOnGameThread([&World, NameFilter, NX, NY, NZ, Radius, X, Y, Z, bDestroy, &Result]()
	{
		const FVector Center(NX * 100.0, NY * 100.0, NZ * 100.0);
		const FString F = LowerUnicode(NameFilter);
		AFGBuildable* Best = nullptr;
		float BestD = TNumericLimits<float>::Max();
		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
			AFGBuildable* B = *It;
			if (!B || !IsValid(B) || B->IsValidLowLevelFast(true) == false) continue;
			if (!LowerUnicode(B->GetClass()->GetName()).Contains(F)) continue;
			const float D = FVector::Dist(B->GetActorLocation(), Center);
			if (D < BestD && D < Radius * 100.0) { BestD = D; Best = B; }
		}
		if (!Best)
		{
			Result = TEXT("{\"error\":\"no matching buildable near\"}");
			return;
		}
		const FVector To(X * 100.0, Y * 100.0, Z * 100.0);
		FHitResult IgnoreHit;
		const bool bMoved = Best->K2_SetActorLocationAndRotation(To, Best->GetActorRotation(), false, IgnoreHit, true);
		if (bDestroy)
		{
			Best->K2_DestroyActor();
			Result = TEXT("{\"destroyed\":true}");
			return;
		}
		const FVector L = Best->GetActorLocation();
		Result = FString::Printf(TEXT("{\"moved\":%s,\"class\":\"%s\",\"from_d_m\":%.1f,\"at\":{\"x\":%.2f,\"y\":%.2f,\"z\":%.2f}}"),
			bMoved ? TEXT("true") : TEXT("false"), *Best->GetClass()->GetName(), BestD / 100.0, L.X / 100.0, L.Y / 100.0, L.Z / 100.0);
	});
	return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
}

FMcpToolResult ToolSetPhase(const TSharedPtr<FJsonObject>& Args)
{
	double Index = 0;
	if (!Args->TryGetNumberField(TEXT("index"), Index))
		return {true, TEXT("{\"error\":\"index (game phase number) required\"}")};

	UWorld* World = GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
	FString Result;
	RunOnGameThread([&World, Index, &Result]()
	{
		AFGGamePhaseManager* PM = AFGGamePhaseManager::Get(World);
		if (!PM)
		{
			Result = TEXT("{\"error\":\"phase manager unavailable\"}");
			return;
		}
		const bool bOk = PM->SetGamePhaseFromGamePhaseIndex((int32)Index);
		const int32 After = PM->GetGamePhaseIndexFromGamePhase(PM->GetCurrentGamePhase());
		Result = FString::Printf(TEXT("{\"ok\":%s,\"wanted\":%d,\"after\":%d}"),
			bOk ? TEXT("true") : TEXT("false"), (int32)Index, After);
	});
	return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
}

// Saves the running game as a new save in the current session, named the way the game names a
// player's own saves (<session>_DDMMYY-HHMMSS). It becomes the newest save, so the main menu's
// Continue loads it, and every earlier save stays as it was.
FMcpToolResult ToolSaveGame(const TSharedPtr<FJsonObject>& Args)
{
	UWorld* World = GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	struct FSaveOutcome
	{
		std::atomic<bool> bDone{false};
		bool bOk = false;
		FString Error;
	};
	const TSharedRef<FSaveOutcome, ESPMode::ThreadSafe> Outcome = MakeShared<FSaveOutcome, ESPMode::ThreadSafe>();
	FString SaveName;
	FString StartError;
	const bool bRan = RunOnGameThread([&World, &SaveName, &StartError, Outcome]()
	{
		UFGSaveSession* Session = UFGSaveSession::Get(World);
		const AFGGameState* GameState = World->GetGameState<AFGGameState>();
		if (!Session || !GameState)
		{
			StartError = TEXT("save system unavailable");
			return;
		}
		if (Session->HasSaveGameOperationPending())
		{
			StartError = TEXT("a save is already in progress");
			return;
		}
		const FString SessionName = GameState->GetSessionName();
		if (SessionName.IsEmpty())
		{
			StartError = TEXT("the game has no session name");
			return;
		}
		SaveName = FString::Printf(TEXT("%s_%s"), *SessionName, *FDateTime::Now().ToString(TEXT("%d%m%y-%H%M%S")));
		Session->SaveGame(SaveName, FOnSaveGameComplete::CreateLambda([Outcome](bool bSuccess, const FText& Error, void*)
		{
			Outcome->bOk = bSuccess;
			Outcome->Error = Error.ToString();
			Outcome->bDone.store(true);
		}), nullptr);
	});
	if (!bRan) return {true, TEXT("{\"error\":\"game thread timeout\"}")};
	if (!StartError.IsEmpty()) return {true, FString::Printf(TEXT("{\"error\":\"%s\"}"), *StartError)};

	// The game writes the save at the end of the frame and finishes it in the background.
	const double Start = FPlatformTime::Seconds();
	while (!Outcome->bDone.load() && FPlatformTime::Seconds() - Start < 60.0)
	{
		FPlatformProcess::Sleep(0.05f);
	}
	if (!Outcome->bDone.load())
	{
		return {true, FString::Printf(TEXT("{\"error\":\"the save did not finish within 60 s\",\"save\":\"%s\"}"), *SaveName)};
	}
	if (!Outcome->bOk)
	{
		return {true, FString::Printf(TEXT("{\"error\":\"the game reported the save failed\",\"save\":\"%s\",\"reason\":\"%s\"}"),
			*SaveName, *Outcome->Error.ReplaceCharWithEscapedChar())};
	}
	return {false, FString::Printf(TEXT("{\"saved\":\"%s\",\"seconds\":%.1f}"), *SaveName, FPlatformTime::Seconds() - Start)};
}


	FMcpToolResult ToolListTrains(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		int32 Limit = 50;
		Args->TryGetNumberField(TEXT("limit"), Limit);

		FString Result;
		RunOnGameThread([&World, Limit, &Result]()
		{
			AFGRailroadSubsystem* RS = AFGRailroadSubsystem::Get(World);
			if (!RS)
			{
				Result = TEXT("{\"error\":\"no railroad subsystem found\"}");
				return;
			}

			TArray<AFGTrain*> AllTrains;
			RS->GetAllTrains(AllTrains);

			TArray<TSharedPtr<FJsonValue>> TrainItems;
			for (AFGTrain* Train : AllTrains)
			{
				if (!Train || !IsValid(Train)) continue;
				if (TrainItems.Num() >= Limit) break;

				TSharedRef<FJsonObject> TrainObj = MakeShared<FJsonObject>();
				TrainObj->SetStringField(TEXT("name"), Train->GetTrainName().ToString());
				TrainObj->SetBoolField(TEXT("isSelfDriving"), Train->IsSelfDrivingEnabled());

				// Locomotives / Vehicles
				TArray<TSharedPtr<FJsonValue>> VehiclesArr;
				if (AFGLocomotive* Master = Train->GetMultipleUnitMaster())
				{
					if (IsValid(Master))
					{
						const FVector Loc = Master->GetActorLocation();
						TSharedRef<FJsonObject> VObj = MakeShared<FJsonObject>();
						VObj->SetStringField(TEXT("class"), Master->GetClass()->GetName());
						VObj->SetNumberField(TEXT("x"), Loc.X / 100.0);
						VObj->SetNumberField(TEXT("y"), Loc.Y / 100.0);
						VObj->SetNumberField(TEXT("z"), Loc.Z / 100.0);
						VehiclesArr.Add(MakeShared<FJsonValueObject>(VObj));
					}
				}
				TrainObj->SetArrayField(TEXT("vehicles"), VehiclesArr);

				// Timetable
				AFGRailroadTimeTable* TT = Train->GetTimeTable();
				if (TT)
				{
					TrainObj->SetNumberField(TEXT("currentStop"), TT->GetCurrentStop());
					TArray<FTimeTableStop> Stops;
					TT->GetStops(Stops);
					TArray<TSharedPtr<FJsonValue>> StopsArr;
					for (int32 i = 0; i < Stops.Num(); ++i)
					{
						const FTimeTableStop& Stop = Stops[i];
						TSharedRef<FJsonObject> StopObj = MakeShared<FJsonObject>();
						StopObj->SetNumberField(TEXT("index"), i);
						FString StationName = TEXT("Unknown");
						if (Stop.Station && IsValid(Stop.Station))
						{
							StationName = Stop.Station->GetStationName().ToString();
							const FVector SLoc = Stop.Station->GetActorLocation();
							StopObj->SetNumberField(TEXT("x"), SLoc.X / 100.0);
							StopObj->SetNumberField(TEXT("y"), SLoc.Y / 100.0);
							StopObj->SetNumberField(TEXT("z"), SLoc.Z / 100.0);
						}
						StopObj->SetStringField(TEXT("stationName"), StationName);
						StopObj->SetNumberField(TEXT("rule"), (int32)Stop.DockingRuleSet.DockingDefinition);
						StopObj->SetNumberField(TEXT("duration"), Stop.DockingRuleSet.DockForDuration);
						StopsArr.Add(MakeShared<FJsonValueObject>(StopObj));
					}
					TrainObj->SetArrayField(TEXT("stops"), StopsArr);
				}
				else
				{
					TrainObj->SetArrayField(TEXT("stops"), TArray<TSharedPtr<FJsonValue>>());
				}

				TrainItems.Add(MakeShared<FJsonValueObject>(TrainObj));
			}

			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalTrains"), AllTrains.Num());
			Root->SetArrayField(TEXT("trains"), TrainItems);

			FString Out;
			TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
			FJsonSerializer::Serialize(Root, Writer);
			Result = MoveTemp(Out);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolSetTrainTimetable(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}

		FString TrainName;
		Args->TryGetStringField(TEXT("train_name"), TrainName);
		double NX = 0.0, NY = 0.0, NZ = 0.0, Radius = 100.0;
		const bool bNear = Args->TryGetNumberField(TEXT("near_x"), NX)
			&& Args->TryGetNumberField(TEXT("near_y"), NY)
			&& Args->TryGetNumberField(TEXT("near_z"), NZ);
		Args->TryGetNumberField(TEXT("radius_m"), Radius);

		bool bSelfDriving = false;
		const bool bHasSelfDriving = Args->TryGetBoolField(TEXT("self_driving"), bSelfDriving);

		const TArray<TSharedPtr<FJsonValue>>* StopsJson = nullptr;
		Args->TryGetArrayField(TEXT("stops"), StopsJson);

		FString Result;
		RunOnGameThread([&World, TrainName, bNear, NX, NY, NZ, Radius, bHasSelfDriving, bSelfDriving, StopsJson, &Result]()
		{
			AFGRailroadSubsystem* RS = AFGRailroadSubsystem::Get(World);
			if (!RS)
			{
				Result = TEXT("{\"error\":\"no railroad subsystem\"}");
				return;
			}

			TArray<AFGTrain*> AllTrains;
			RS->GetAllTrains(AllTrains);

			// Find target train
			AFGTrain* TargetTrain = nullptr;
			const FVector NearPos(NX * 100.0, NY * 100.0, NZ * 100.0);
			float BestDistSq = (Radius * 100.0) * (Radius * 100.0);

			for (AFGTrain* T : AllTrains)
			{
				if (!T || !IsValid(T)) continue;
				if (!TrainName.IsEmpty() && T->GetTrainName().ToString().Contains(TrainName))
				{
					TargetTrain = T;
					break;
				}
				if (bNear)
				{
					for (const TObjectPtr<AFGRailroadVehicle>& V : T->mConsistData.Vehicles)
					{
						if (!V || !IsValid(V.Get())) continue;
						const float DistSq = FVector::DistSquared(V->GetActorLocation(), NearPos);
						if (DistSq < BestDistSq)
						{
							BestDistSq = DistSq;
							TargetTrain = T;
						}
					}
					if (AFGLocomotive* Master = T->GetMultipleUnitMaster())
					{
						const float DistSq = FVector::DistSquared(Master->GetActorLocation(), NearPos);
						if (DistSq < BestDistSq)
						{
							BestDistSq = DistSq;
							TargetTrain = T;
						}
					}
				}
			}

			if (!TargetTrain)
			{
				Result = TEXT("{\"error\":\"no matching train found\"}");
				return;
			}

			AFGRailroadTimeTable* TT = TargetTrain->GetTimeTable();
			if (!TT)
			{
				TT = TargetTrain->NewTimeTable();
			}
			if (!TT)
			{
				Result = TEXT("{\"error\":\"failed to get or create timetable for train\"}");
				return;
			}

			// Collect all stations in world to resolve station names / coordinates
			TArray<AFGTrainStationIdentifier*> AllStations;
			RS->GetAllTrainStations(AllStations);

			if (StopsJson)
			{
				TArray<FTimeTableStop> NewStops;
				for (const TSharedPtr<FJsonValue>& StopVal : *StopsJson)
				{
					const TSharedPtr<FJsonObject> StopObj = StopVal->AsObject();
					if (!StopObj.IsValid()) continue;

					FString StationName;
					StopObj->TryGetStringField(TEXT("station_name"), StationName);
					double SX = 0.0, SY = 0.0, SZ = 0.0;
					const bool bStopNear = StopObj->TryGetNumberField(TEXT("near_x"), SX)
						&& StopObj->TryGetNumberField(TEXT("near_y"), SY)
						&& StopObj->TryGetNumberField(TEXT("near_z"), SZ);

					AFGTrainStationIdentifier* BestStation = nullptr;
					float BestStationDistSq = 1e12f;

					for (AFGTrainStationIdentifier* St : AllStations)
					{
						if (!St || !IsValid(St)) continue;
						if (!StationName.IsEmpty() && St->GetStationName().ToString().Contains(StationName))
						{
							BestStation = St;
							break;
						}
						if (bStopNear)
						{
							const float DSq = FVector::DistSquared(St->GetActorLocation(), FVector(SX * 100.0, SY * 100.0, SZ * 100.0));
							if (DSq < BestStationDistSq)
							{
								BestStationDistSq = DSq;
								BestStation = St;
							}
						}
					}

					if (!BestStation)
					{
						Result = FString::Printf(TEXT("{\"error\":\"station not found: %s\"}"), *StationName);
						return;
					}

					FTimeTableStop Stop;
					Stop.Station = BestStation;

					FString RuleStr;
					StopObj->TryGetStringField(TEXT("rule"), RuleStr);
					double Duration = 0.0;
					StopObj->TryGetNumberField(TEXT("duration"), Duration);

					Stop.DockingRuleSet.DockForDuration = Duration;
					if (RuleStr == TEXT("full") || RuleStr == TEXT("fully_load_unload"))
					{
						Stop.DockingRuleSet.DockingDefinition = ETrainDockingDefinition::TDD_FullyLoadUnload;
					}
					else
					{
						Stop.DockingRuleSet.DockingDefinition = ETrainDockingDefinition::TDD_LoadUnloadOnce;
					}

					NewStops.Add(Stop);
				}

				TT->SetStops(NewStops);
			}

			if (bHasSelfDriving)
			{
				TargetTrain->SetSelfDrivingEnabled(bSelfDriving);
			}

			TSharedRef<FJsonObject> Resp = MakeShared<FJsonObject>();
			Resp->SetBoolField(TEXT("ok"), true);
			Resp->SetStringField(TEXT("trainName"), TargetTrain->GetTrainName().ToString());
			Resp->SetBoolField(TEXT("isSelfDriving"), TargetTrain->IsSelfDrivingEnabled());
			Resp->SetNumberField(TEXT("numStops"), TT->GetNumStops());

			FString Out;
			TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
			FJsonSerializer::Serialize(Resp, Writer);
			Result = MoveTemp(Out);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolSetTrainSelfDriving(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}

		FString TrainName;
		Args->TryGetStringField(TEXT("train_name"), TrainName);
		bool bEnable = true;
		Args->TryGetBoolField(TEXT("enabled"), bEnable);

		FString Result;
		RunOnGameThread([&World, TrainName, bEnable, &Result]()
		{
			AFGRailroadSubsystem* RS = AFGRailroadSubsystem::Get(World);
			if (!RS)
			{
				Result = TEXT("{\"error\":\"no railroad subsystem\"}");
				return;
			}

			TArray<AFGTrain*> AllTrains;
			RS->GetAllTrains(AllTrains);

			AFGTrain* TargetTrain = nullptr;
			for (AFGTrain* T : AllTrains)
			{
				if (T && IsValid(T) && T->GetTrainName().ToString().Contains(TrainName))
				{
					TargetTrain = T;
					break;
				}
			}

			if (!TargetTrain)
			{
				Result = TEXT("{\"error\":\"no matching train found\"}");
				return;
			}

			TargetTrain->SetSelfDrivingEnabled(bEnable);

			Result = FString::Printf(TEXT("{\"ok\":true,\"trainName\":\"%s\",\"isSelfDriving\":%s}"),
				*TargetTrain->GetTrainName().ToString(),
				TargetTrain->IsSelfDrivingEnabled() ? TEXT("true") : TEXT("false"));
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

FString FMcpTools::GetToolsListJson()
{
	static const TCHAR* ToolsJsonA = LR"json([
	{"name":"get_game_info","description":"Current map name and world time.","inputSchema":{"type":"object","properties":{}}},
	{"name":"get_player_state","description":"Player position (meters), yaw, health, velocity.","inputSchema":{"type":"object","properties":{}}},
	{"name":"list_buildables","description":"List built machines/structures with class and location. Args: max (int, default 100).","inputSchema":{"type":"object","properties":{"max":{"type":"integer"}}}},
	{"name":"get_buildables_summary","description":"Histogram of all built objects grouped by class name, sorted by count.","inputSchema":{"type":"object","properties":{}}},
	{"name":"find_buildables","description":"Find buildables by class-name substring and/or radius around a point (meters): class, position, yaw, object path (actors), distance_m when a point is given; nearest first. Includes lightweight pieces (foundations, walls, catwalks; marked lightweight: true) at their real positions. Args: name (string), near_x/near_y (numbers: the point), near_z (optional: without it the radius is measured flat), radius_m (default 100), limit (default 50), include_lightweight (default true).","inputSchema":{"type":"object","properties":{"name":{"type":"string"},"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"limit":{"type":"integer"},"include_lightweight":{"type":"boolean"}}}},
	{"name":"get_player_inventory","description":"Player inventory: item display names and counts, total slots.","inputSchema":{"type":"object","properties":{}}},
	{"name":"list_storages","description":"Storage containers with contents: items (one entry per inventory slot) and totals (one per item). With a point, nearest first, each with distance_m. totalStorages counts every one that qualifies, listed or not. Args: limit (default 25), include_empty (bool), near_x/near_y + radius_m (default 200) filter, near_z optional (without it the radius is flat).","inputSchema":{"type":"object","properties":{"limit":{"type":"integer"},"include_empty":{"type":"boolean"},"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"}}}},
	{"name":"set_recipe","description":"Set the recipe of the manufacturer nearest a point, by product or by recipe name, among the recipes the machine has. product: the item's exact name wins over a name that only contains it, and the standard recipe over an alternate. recipe: the recipe's name, with or without 'Alternate: ' ('Cast Screw'), else a part of it. Equal matches are refused with the list; no match lists the machine's recipes. A change first moves the parts in the machine to the player, as the game's recipe window does. The reply names the recipe, its class, its products and whether it changed. Args: x,y,z (meters), product or recipe, radius_m (default 10).","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"product":{"type":"string"},"recipe":{"type":"string"},"radius_m":{"type":"number"}},"required":["x","y","z"]}},
	{"name":"get_ground_z","description":"Terrain/building surface Z (meters) at x,y via down-ward trace. Args: x,y (meters).","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"}},"required":["x","y"]}},
	{"name":"get_resource_nodes","description":"Resource nodes: resource name, purity (Impure/Normal/Pure), location in meters. Args: limit (default 60).","inputSchema":{"type":"object","properties":{"limit":{"type":"integer"}}}},
	{"name":"list_recipes","description":"Game crafting/build recipes (products + ingredients with display names; buildable recipes marked with hologram class). Args: item (substring filter on product names, e.g. 'conveyor'), limit (default 40).","inputSchema":{"type":"object","properties":{"item":{"type":"string"},"limit":{"type":"integer"}}}},
	{"name":"teleport_player","description":"Teleport the player to x,y,z in meters, with no fall speed carried over. Optional yaw and pitch (degrees) set where the camera looks: yaw 0 = +X (east), -90 = -Y (north), 90 = +Y (south); pitch positive looks up.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"yaw":{"type":"number"},"pitch":{"type":"number"}},"required":["x","y","z"]}},
	{"name":"lightweight_convert","description":"Start the game's instance converter at a point: while it stands, lightweight pieces (foundations, walls, catwalks, pillars) within radius_m get temporary local actors, the same ones the build gun uses to aim at them. The pieces themselves stay lightweight: the game keeps these kinds lightweight always, and saves them that way. To remove them use lightweight_remove; find_buildables lists them with their real positions.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"}},"required":["x","y","z"]}},
	{"name":"lightweight_list","description":"List lightweight instanced buildables (foundations/walls) near x,y within radius_m: class, index, position.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"}},"required":["x","y"]}},
	{"name":"lightweight_remove","description":"Dismantle lightweight buildables (foundations, walls, ramps, catwalks, pillars, beams: pieces the game keeps as instances) near x,y (z optional: without it the radius is measured flat) within radius_m (default 50), as a player's dismantle does: they leave the world and their cost goes to the player's inventory, the rest into a crate. Args: name (class-name part filter), apply (default true; false lists what would go and its refund), refund (default true), limit (default 1000).","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"name":{"type":"string"},"apply":{"type":"boolean"},"refund":{"type":"boolean"},"limit":{"type":"integer"}},"required":["x","y"]}},
	{"name":"spawn_buildable","description":"Spawn a buildable class directly (for special classes with no build recipe, e.g. Build_Hub_C). Args: query (exact class name preferred), x,y,z (meters), yaw (deg), charge (bool, default false: take the build cost from the player's inventory, refuse if short, and record the recipe so dismantle refunds it; without it the spawn is free and dismantle refunds nothing).","inputSchema":{"type":"object","properties":{"query":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"yaw":{"type":"number"},"charge":{"type":"boolean"}},"required":["query"]}},
	{"name":"move_buildable","description":"Move the nearest buildable whose class contains 'name' (from near_x/y/z within radius_m) to x,y,z. Useful for relocating stasis-parked buildables. Args: name, near_x,near_y,near_z, radius_m, x,y,z.","inputSchema":{"type":"object","properties":{"name":{"type":"string"},"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["name","x","y","z"]}},
)json";
	static const TCHAR* ToolsJsonA2 = LR"json(
	{"name":"save_game","description":"Save the running game as a new save in the current session, named like the player's own saves (<session>_DDMMYY-HHMMSS). It becomes the newest save (the main menu's Continue loads it); earlier saves are untouched. Waits until the save is written. No args.","inputSchema":{"type":"object","properties":{}}},
	{"name":"set_phase","description":"Set the game phase (legit advanced game rule, unlocks research trees up to that phase). Args: index (0-based phase number).","inputSchema":{"type":"object","properties":{"index":{"type":"integer"}},"required":["index"]}},
	{"name":"give_item","description":"Give items to the player inventory (or nearest storage at storage_x/y/z). Args: item (display name like 'Steel Ingot' or class), count (default 1, max 10000), optional storage_x/storage_y/storage_z.","inputSchema":{"type":"object","properties":{"item":{"type":"string"},"count":{"type":"integer"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"}},"required":["item"]}},
	{"name":"build","description":"Build through the game's hologram pipeline exactly like a player: recipe match -> hologram placement/snapping/ground adjust -> game validates (clearance, floor, materials) -> Construct. Consumes cost from player inventory. Args: query (product display name or class substring, e.g. 'Smelter', 'Foundation'), x,y,z (meters), yaw (deg), grid (number: snap x,y to world-grid cell centers, use 8 for foundations), flat_z (number meters: force the whole piece onto one absolute Z plane, level floors over uneven terrain), dry_run (bool: run full placement+validation, report valid/reasons WITHOUT constructing), force (bool: place past the refusals for clipping through rock, terrain or other buildings: clearance, floor, aim, placement; cost, players, creatures and snapping still refuse; the reply's forced names what was placed past). Miners and other extractors snap to the nearest resource node within 120 m of x,y (a free one first) and yaw turns them on it; a node under a destructible rock is refused with coveredBy. build_mode (optional): one of the hologram's own build modes by name (replies list buildModes when there are several); with none given, a hologram that would start on a lift starts on the floor. Splitters, mergers and pipe attachments snap onto the belt, lift or pipe nearest x,y,z within 2 m (reply: snappedTo, snapAt), and otherwise stand where aimed. blueprint (instead of query): place a saved blueprint of this session by name (see blueprints), with the same yaw, grid, flat_z, dry_run and build_mode; its cost comes from the player's inventory. zoop {x,y,z}: extra copies along the piece's own forward, right and up axes (negative for the other way), as the build gun's zoop; the game's per-zoop limit is raised when asked for more (reply: zoop asked, instances, gameMax).","inputSchema":{"type":"object","properties":{"query":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"yaw":{"type":"number"},"grid":{"type":"number"},"flat_z":{"type":"number"},"dry_run":{"type":"boolean"},"force":{"type":"boolean"},"build_mode":{"type":"string"},"blueprint":{"type":"string"},"zoop":{"type":"object","properties":{"x":{"type":"integer"},"y":{"type":"integer"},"z":{"type":"integer"}}}},"required":["x","y","z"]}},
	{"name":"build_belt","description":"Lay a line like a player: a conveyor belt or lift, pipe, hypertube or railway track, chosen by query. The hologram snaps to a connector near from_* and near to_* (a belt starts at an OUTPUT and ends at an INPUT; pipes, hypertubes and tracks take any free end). With no connector near from_*, the line starts on a support standing on the surface below that point, raised to from_z; with none near to_*, it ends on a support below to_*, raised to to_z (within the support's height range; supportHeightSet says where the height was set directly). The game routes the spline (bends, inclines, supports) and connects the ends itself. The reply gives kind, from and to (null where the end was free) and connectedAfter. Same as build_line. Args: from_x,from_y,from_z,to_x,to_y,to_z (meters), radius_m (default 6), query (belt product name, default 'Conveyor Belt Mk1'), mode ('straight' = game orthogonal build mode, only 90-degree corners; 'curve' = free spline mode; both native in-game modes), via ([{x,y,z}] meters: points the route passes through at their height; each ends one line on a support there and the next line starts on its end, so the reply lists legs and says whether the route is complete; lifts take none), max_steps (default 10), dry_run (bool). Every reply includes path: the spline points, length and poles as planned, so a dry run shows where the belt would run.","inputSchema":{"type":"object","properties":{"from_x":{"type":"number"},"from_y":{"type":"number"},"from_z":{"type":"number"},"to_x":{"type":"number"},"to_y":{"type":"number"},"to_z":{"type":"number"},"radius_m":{"type":"number"},"query":{"type":"string"},"mode":{"type":"string","enum":["straight","curve"]},"via":{"type":"array","items":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}}}},"max_steps":{"type":"integer"},"dry_run":{"type":"boolean"}},"required":["from_x","from_y","from_z","to_x","to_y","to_z"]}},
	{"name":"build_many","description":"Batch build in one call: items[] where each item has the same fields as build (query,x,y,z,yaw,grid,flat_z,dry_run). Runs sequentially through the same hologram pipeline; returns per-item results plus built/failed counts.","inputSchema":{"type":"object","properties":{"items":{"type":"array","items":{"type":"object","properties":{"query":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"yaw":{"type":"number"},"grid":{"type":"number"},"flat_z":{"type":"number"},"dry_run":{"type":"boolean"}},"required":["query","x","y","z"]}}},"required":["items"]}},
)json";
	static const TCHAR* ToolsJsonB = LR"json(
	{"name":"wire","description":"Run a power line like a player: wire hologram snaps between the power connector near x1,y1,z1 and the one near x2,y2,z2 (machine<->pole or pole<->pole), then verifies both ends share one power circuit. alreadyConnected: a wire already runs between the two. Args: x1,y1,z1,x2,y2,z2 (meters), r1,r2 search radius m.","inputSchema":{"type":"object","properties":{"x1":{"type":"number"},"y1":{"type":"number"},"z1":{"type":"number"},"x2":{"type":"number"},"y2":{"type":"number"},"z2":{"type":"number"},"r1":{"type":"number"},"r2":{"type":"number"}},"required":["x1","y1","z1","x2","y2","z2"]}},
	{"name":"get_machine_status","description":"Factories near point: class, location, current recipe products, connections (in/out, connected, item on output). Args: near_x,near_y,near_z,radius_m (default 50), class substring filter, limit (default 15).","inputSchema":{"type":"object","properties":{"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"class":{"type":"string"},"limit":{"type":"integer"}},"required":["near_x","near_y","near_z"]}},
	{"name":"power_check","description":"Power diagnostics near a point (flat radius), nearest first: generators (canStart, capacity MW, fuel) and consumers (object path, distance_m, actual vs target consumption MW, net: on a circuit, hasPower, fuseTriggered). totalGenerators and totalConsumers count every one in range, listed or not. Args: near_x,near_y, radius_m (default 80), limit (of each list, default 30, at most 1000), start (bool: start the listed generators).","inputSchema":{"type":"object","properties":{"near_x":{"type":"number"},"near_y":{"type":"number"},"radius_m":{"type":"number"},"limit":{"type":"integer"},"start":{"type":"boolean"}},"required":["near_x","near_y"]}},
	{"name":"dismantle","description":"Dismantle nearest buildable to x,y,z within radius_m (optional name substring filter), refunding its cost and contents like the build gun: into the player inventory, overflow into a dismantle crate. Args: x,y,z,radius_m,name,apply (default true; false = preview target only),force (hard-destroy if the game event leaves the actor alive).","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"name":{"type":"string"},"apply":{"type":"boolean"},"force":{"type":"boolean"}},"required":["x","y","z"]}}
])json";
	static const TCHAR* ToolsJsonRailroad = LR"json(
	,{"name":"list_trains","description":"List all trains on the railroad network: train name, self-driving status, vehicles, current stop, and configured timetable stops with rules and wait durations. Args: limit (default 50).","inputSchema":{"type":"object","properties":{"limit":{"type":"integer"}}}},
	{"name":"set_train_timetable","description":"Configure timetable and self-driving status of a train. Target train by train_name or near locomotive coords. Stops: array of { station_name, near_x/y/z, rule ('once'|'full'), duration (seconds) }. Toggle self_driving (bool).","inputSchema":{"type":"object","properties":{"train_name":{"type":"string"},"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"self_driving":{"type":"boolean"},"stops":{"type":"array","items":{"type":"object","properties":{"station_name":{"type":"string"},"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"rule":{"type":"string","enum":["once","full"]},"duration":{"type":"number"}}}}}}},
	{"name":"set_train_self_driving","description":"Enable or disable self-driving for a specific train by name. Args: train_name (string), enabled (bool, default true).","inputSchema":{"type":"object","properties":{"train_name":{"type":"string"},"enabled":{"type":"boolean"}},"required":["train_name"]}}
)json";
	FString BStr = FString(ToolsJsonB).TrimEnd();
	if (BStr.EndsWith(TEXT("]"))) {
		BStr.LeftChopInline(1);
	}
	FString Extra;
	for (const FMcpExtraTool& Tool : GetMcpExtraTools())
	{
		Extra += TEXT(",") + Tool.SchemaJson;
	}
	return FString(ToolsJsonA) + FString(ToolsJsonA2) + BStr + FString(ToolsJsonRailroad) + Extra + TEXT("]");
}

FMcpToolResult FMcpTools::Call(const FString& ToolName, const FString& ParamsJson)
{
	const TSharedPtr<FJsonObject> Args = ParseArgs(ParamsJson);

	if (ToolName == TEXT("get_game_info"))
	{
		FString Result;
		if (!RunOnGameThread([&Result]()
			{
				UWorld* World = GetGameWorld();
				Result = World
					? FString::Printf(TEXT("{\"mapName\":\"%s\",\"worldTimeSeconds\":%.1f}"), *World->GetMapName(), World->GetTimeSeconds())
					: FString(TEXT("{\"error\":\"no active game world\"}"));
			}))
		{
			return {true, TEXT("{\"error\":\"game thread timeout\"}")};
		}
		return {false, Result};
	}
	if (ToolName == TEXT("get_player_state"))
	{
		return ToolGetPlayerState();
	}
	if (ToolName == TEXT("list_buildables"))
	{
		return ToolListBuildables(Args);
	}
	if (ToolName == TEXT("get_buildables_summary"))
	{
		return ToolBuildablesSummary();
	}
	if (ToolName == TEXT("find_buildables"))
	{
		return ToolFindBuildables(Args);
	}
	if (ToolName == TEXT("get_player_inventory"))
	{
		return ToolPlayerInventory();
	}
	if (ToolName == TEXT("list_storages"))
	{
		return ToolListStorages(Args);
	}
	if (ToolName == TEXT("get_resource_nodes"))
	{
		return ToolResourceNodes(Args);
	}
	if (ToolName == TEXT("list_recipes"))
	{
		return ToolListRecipes(Args);
	}
	if (ToolName == TEXT("set_recipe"))
	{
		return ToolSetRecipe(Args);
	}
	if (ToolName == TEXT("get_ground_z"))
	{
		return ToolGroundZ(Args);
	}
	if (ToolName == TEXT("build_many"))
		return ToolBuildMany(Args);
	if (ToolName == TEXT("build_belt"))
	{
		return ToolBuildBelt(Args);
	}
	if (ToolName == TEXT("power_check"))
		return ToolPowerCheck(Args);
	if (ToolName == TEXT("wire"))
		return ToolWire(Args);
	if (ToolName == TEXT("get_machine_status"))
	{
		return ToolMachineStatus(Args);
	}
	if (ToolName == TEXT("give_item"))
	{
		return ToolGiveItem(Args);
	}
	if (ToolName == TEXT("build"))
	{
		return ToolBuild(Args);
	}
	if (ToolName == TEXT("dismantle"))
	{
		return ToolDismantle(Args);
	}
	if (ToolName == TEXT("teleport_player"))
	{
		return ToolTeleportPlayer(Args);
	}
	if (ToolName == TEXT("lightweight_convert"))
	{
		return ToolLightweightConvert(Args);
	}
	if (ToolName == TEXT("lightweight_list"))
	{
		return ToolLightweightList(Args);
	}
	if (ToolName == TEXT("lightweight_remove"))
	{
		return ToolLightweightRemove(Args);
	}
	if (ToolName == TEXT("construct_test"))
	{
		return ToolConstructTest(Args);
	}
	if (ToolName == TEXT("spawn_buildable"))
	{
		return ToolSpawnBuildable(Args);
	}
	if (ToolName == TEXT("move_buildable"))
	{
		return ToolMoveBuildable(Args);
	}
	if (ToolName == TEXT("set_phase"))
	{
		return ToolSetPhase(Args);
	}
	if (ToolName == TEXT("save_game"))
	{
		return ToolSaveGame(Args);
	}
	if (ToolName == TEXT("list_trains"))
	{
		return ToolListTrains(Args);
	}
	if (ToolName == TEXT("set_train_timetable"))
	{
		return ToolSetTrainTimetable(Args);
	}
	if (ToolName == TEXT("set_train_self_driving"))
	{
		return ToolSetTrainSelfDriving(Args);
	}

	for (const FMcpExtraTool& Tool : GetMcpExtraTools())
	{
		if (Tool.Name == ToolName)
		{
			return Tool.Run(Args);
		}
	}

	FMcpToolResult Unknown;
	Unknown.bIsError = true;
	Unknown.Text = FString::Printf(TEXT("{\"error\":\"unknown tool: %s\"}"), *ToolName);
	return Unknown;
}

namespace
{
	FMcpToolRegistrar RegisterBuildLine({
		TEXT("build_line"),
		LR"json({"name":"build_line","description":"Lay a line like a player: a conveyor belt or lift, pipe, hypertube or railway track, chosen by query (required; e.g. 'Conveyor Belt Mk3', 'Conveyor Lift Mk2', 'Pipeline Mk2', 'Hypertube', 'Railway'). The hologram snaps to a connector near from_* and near to_* within radius_m (a belt starts at an OUTPUT and ends at an INPUT; pipes, hypertubes and tracks take any free end). With no connector near from_*, the line starts on a support standing on the surface below that point, raised to from_z; with none near to_*, it ends on a support below to_*, raised to to_z (within the support's height range; supportHeightSet says where the height was set directly). The game routes the spline (bends, inclines, supports) and connects the ends itself. mode: straight or curve where the line has those build modes. via: points the route passes through at their height; each ends one line on a support there and the next line starts on its end, so the reply lists legs and says whether the route is complete (lifts take none). A lift runs from its bottom at from_* to its top at to_* (a connector or the height asked); the reply gives liftHeightM and liftHeightAskedM. dry_run: validate without building. force: place past the refusals for clipping through rock, terrain or other buildings (clearance, floor, aim, placement); cost, players, creatures, snapping and the line's shape still refuse; forced and forcedAtClicks name what was placed past. Returns kind, from and to (null where an end was free), connectedAfter, and path (spline points, length, supports).","inputSchema":{"type":"object","properties":{"query":{"type":"string"},"from_x":{"type":"number"},"from_y":{"type":"number"},"from_z":{"type":"number"},"to_x":{"type":"number"},"to_y":{"type":"number"},"to_z":{"type":"number"},"radius_m":{"type":"number"},"mode":{"type":"string","enum":["straight","curve"]},"via":{"type":"array","items":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}}}},"max_steps":{"type":"integer"},"dry_run":{"type":"boolean"},"force":{"type":"boolean"}},"required":["query","from_x","from_y","from_z","to_x","to_y","to_z"]}})json",
		&ToolBuildBelt});
}
