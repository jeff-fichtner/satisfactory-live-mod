// The world around the factory: time of day; what lies near a point (item pickups, crash sites,
// creatures, vehicles); every vehicle and drone with its fuel and cargo; the dimensional depot's
// contents, limits and transfers; and opening a crash site with the player's items.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Buildables/FGBuildableDroneStation.h"
#include "Creature/FGCreature.h"
#include "Creature/FGCreatureFamily.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGBuildingTagInterface.h"
#include "FGCentralStorageSubsystem.h"
#include "FGCharacterPlayer.h"
#include "FGDropPod.h"
#include "FGDroneVehicle.h"
#include "FGHealthComponent.h"
#include "FGInventoryComponent.h"
#include "FGItemPickup.h"
#include "FGTimeSubsystem.h"
#include "GameFramework/PlayerController.h"
#include "Resources/FGItemDescriptor.h"
#include "UObject/UObjectIterator.h"
#include "WheeledVehicles/FGWheeledVehicle.h"

namespace
{
	FString WorldItemName(TSubclassOf<UFGItemDescriptor> Cls)
	{
		return Cls ? UFGItemDescriptor::GetItemName(Cls).ToString() : FString();
	}

	FString WorldNameKey(const FString& Name)
	{
		FString Key;
		for (const TCHAR C : Name.ToLower())
		{
			if (FChar::IsAlnum(C) || C > 127)
			{
				Key.AppendChar(C);
			}
		}
		return Key;
	}

	// An item by display or class name, ignoring case and punctuation: the exact name wins, else
	// the shortest name containing the query.
	TSubclassOf<UFGItemDescriptor> WorldFindItem(const FString& Query)
	{
		const FString Key = WorldNameKey(Query);
		TSubclassOf<UFGItemDescriptor> Partial = nullptr;
		int32 PartialLen = TNumericLimits<int32>::Max();
		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* Cls = *It;
			if (!Cls->IsChildOf(UFGItemDescriptor::StaticClass()) || Cls->HasAnyClassFlags(CLASS_Abstract))
			{
				continue;
			}
			if (Cls->GetName().StartsWith(TEXT("SKEL_")) || Cls->GetName().StartsWith(TEXT("REINST_")))
			{
				continue;
			}
			const FString Disp = WorldItemName(Cls);
			const FString DispKey = WorldNameKey(Disp);
			const FString ClassKey = WorldNameKey(Cls->GetName());
			if (DispKey == Key || ClassKey == Key)
			{
				return Cls;
			}
			if (!Key.IsEmpty() && (DispKey.Contains(Key) || ClassKey.Contains(Key)) && Disp.Len() < PartialLen)
			{
				Partial = Cls;
				PartialLen = Disp.Len();
			}
		}
		return Partial;
	}

	/** Item totals in an inventory: [{item, amount}]. */
	TArray<TSharedPtr<FJsonValue>> WorldInventoryTotals(UFGInventoryComponent* Inv)
	{
		TArray<TSharedPtr<FJsonValue>> List;
		if (!Inv)
		{
			return List;
		}
		TMap<FString, int32> Totals;
		TArray<FString> Order;
		for (int32 i = 0; i < Inv->GetSizeLinear(); ++i)
		{
			FInventoryStack Stack;
			if (!Inv->GetStackFromIndex(i, Stack) || !Stack.HasItems())
			{
				continue;
			}
			const FString Name = WorldItemName(Stack.Item.GetItemClass());
			if (!Totals.Contains(Name))
			{
				Order.Add(Name);
			}
			Totals.FindOrAdd(Name) += Stack.NumItems;
		}
		for (const FString& Name : Order)
		{
			TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
			E->SetStringField(TEXT("item"), Name);
			E->SetNumberField(TEXT("amount"), Totals[Name]);
			List.Add(MakeShared<FJsonValueObject>(E));
		}
		return List;
	}

	AFGCharacterPlayer* WorldPlayer(UWorld* World)
	{
		APlayerController* PC = World->GetFirstPlayerController();
		return PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
	}

	TSharedRef<FJsonObject> WorldBase(AActor* A, const FVector& From, bool bUseZ)
	{
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetStringField(TEXT("object"), A->GetPathName());
		J->SetStringField(TEXT("class"), A->GetClass()->GetName());
		J->SetObjectField(TEXT("at"), McpGame::PointToJson(A->GetActorLocation()));
		const double D = bUseZ ? FVector::Dist(A->GetActorLocation(), From) : FVector::Dist2D(A->GetActorLocation(), From);
		J->SetNumberField(TEXT("distance_m"), FMath::RoundToDouble(McpGame::ToMeters(D) * 10.0) / 10.0);
		return J;
	}

	FString WorldStationName(AFGBuildableDroneStation* S)
	{
		if (!S)
		{
			return FString();
		}
		if (S->GetClass()->ImplementsInterface(UFGBuildingTagInterface::StaticClass()))
		{
			const FString Tag = IFGBuildingTagInterface::Execute_GetBuildingTag(S);
			if (!Tag.IsEmpty())
			{
				return Tag;
			}
		}
		return S->GetPathName();
	}

	TSharedRef<FJsonObject> WorldTimeJson(AFGTimeOfDaySubsystem* T)
	{
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetNumberField(TEXT("hours"), T->GetHours());
		J->SetNumberField(TEXT("minutes"), T->GetMinutes());
		J->SetNumberField(TEXT("daySeconds"), T->GetDaySeconds());
		J->SetNumberField(TEXT("normalizedTimeOfDay"), T->GetNormalizedTimeOfDay());
		J->SetBoolField(TEXT("isDay"), T->IsDay());
		J->SetBoolField(TEXT("isNight"), T->IsNight());
		J->SetNumberField(TEXT("passedDays"), T->GetPassedDays());
		J->SetNumberField(TEXT("daysSinceLastDeath"), T->GetNumberOfDaysSinceLastDeath());
		J->SetNumberField(TEXT("dayLengthMinutes"), T->GetDayLength());
		J->SetNumberField(TEXT("nightLengthMinutes"), T->GetNightLength());
		return J;
	}

	FMcpToolResult ToolWorldTime(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, &Result]()
		{
			AFGTimeOfDaySubsystem* T = AFGTimeOfDaySubsystem::Get(World);
			Result = T ? McpGame::Ok(WorldTimeJson(T)) : McpGame::Error(TEXT("no time subsystem"));
		});
		return Result;
	}

	FMcpToolResult ToolSetWorldTime(const TSharedPtr<FJsonObject>& Args)
	{
		double Hour = 0;
		const bool bHour = McpGame::ReadNumber(Args, TEXT("hour"), Hour);
		double Speed = 1;
		const bool bSpeed = McpGame::ReadNumber(Args, TEXT("speed_multiplier"), Speed);
		if (!bHour && !bSpeed)
		{
			return McpGame::Error(TEXT("nothing to set: give hour (0-24) and/or speed_multiplier"));
		}
		if (bHour && (Hour < 0 || Hour >= 24))
		{
			return McpGame::Error(TEXT("hour must be from 0 up to (not including) 24"));
		}
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, bHour, Hour, bSpeed, Speed, &Result]()
		{
			AFGTimeOfDaySubsystem* T = AFGTimeOfDaySubsystem::Get(World);
			if (!T)
			{
				Result = McpGame::Error(TEXT("no time subsystem"));
				return;
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetObjectField(TEXT("before"), WorldTimeJson(T));
			if (bHour)
			{
				T->SetDaySeconds(static_cast<float>(Hour * 3600.0));
			}
			if (bSpeed)
			{
				T->SetTimeSpeedMultiplier(static_cast<float>(Speed));
				Out->SetNumberField(TEXT("speedMultiplierSet"), Speed);
			}
			T->ForceReplicateTimeToClients();
			Out->SetObjectField(TEXT("after"), WorldTimeJson(T));
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	TSharedRef<FJsonObject> WorldCrashSiteJson(AFGDropPod* Pod, const FVector& From, bool bUseZ)
	{
		TSharedRef<FJsonObject> J = WorldBase(Pod, From, bUseZ);
		J->SetBoolField(TEXT("opened"), Pod->HasBeenOpened());
		J->SetBoolField(TEXT("looted"), Pod->HasBeenLooted());
		const FFGDropPodUnlockCost Cost = Pod->GetUnlockCost();
		TSharedRef<FJsonObject> C = MakeShared<FJsonObject>();
		switch (Cost.CostType)
		{
		case EFGDropPodUnlockCostType::Item:
			C->SetStringField(TEXT("type"), TEXT("item"));
			C->SetStringField(TEXT("item"), WorldItemName(Cost.ItemCost.ItemClass));
			C->SetNumberField(TEXT("amount"), Cost.ItemCost.Amount);
			break;
		case EFGDropPodUnlockCostType::Power:
			C->SetStringField(TEXT("type"), TEXT("power"));
			C->SetNumberField(TEXT("powerMW"), Cost.PowerConsumption);
			break;
		default:
			C->SetStringField(TEXT("type"), TEXT("none"));
			break;
		}
		J->SetObjectField(TEXT("unlockCost"), C);
		J->SetStringField(TEXT("reward"), WorldItemName(Pod->GetUnlockRewardClass()));
		J->SetArrayField(TEXT("loot"), WorldInventoryTotals(Pod->GetLootInventory()));
		return J;
	}

	TSharedRef<FJsonObject> WorldVehicleJson(AActor* A, const FVector& From, bool bUseZ)
	{
		TSharedRef<FJsonObject> J = WorldBase(A, From, bUseZ);
		if (AFGWheeledVehicle* V = Cast<AFGWheeledVehicle>(A))
		{
			J->SetStringField(TEXT("kind"), TEXT("wheeled"));
			J->SetNumberField(TEXT("speedKmh"), V->GetSpeedInKMH());
			J->SetBoolField(TEXT("hasFuel"), V->HasFuel());
			J->SetArrayField(TEXT("fuel"), WorldInventoryTotals(V->GetFuelInventory()));
			J->SetArrayField(TEXT("cargo"), WorldInventoryTotals(V->GetStorageInventory()));
		}
		else if (AFGDroneVehicle* D = Cast<AFGDroneVehicle>(A))
		{
			J->SetStringField(TEXT("kind"), TEXT("drone"));
			J->SetStringField(TEXT("home"), WorldStationName(D->GetHomeStation()));
			J->SetStringField(TEXT("dockedAt"), WorldStationName(D->GetDockedStation()));
			J->SetStringField(TEXT("headingTo"), WorldStationName(D->GetCurrentDestinationStation()));
			J->SetArrayField(TEXT("cargo"), WorldInventoryTotals(D->GetStorageInventory()));
		}
		return J;
	}

	FMcpToolResult ToolNearby(const TSharedPtr<FJsonObject>& Args)
	{
		double NX = 0, NY = 0, NZ = 0;
		const bool bNX = McpGame::ReadNumber(Args, TEXT("near_x"), NX);
		const bool bNY = McpGame::ReadNumber(Args, TEXT("near_y"), NY);
		const bool bNZ = McpGame::ReadNumber(Args, TEXT("near_z"), NZ);
		if (bNX != bNY)
		{
			return McpGame::Error(TEXT("give near_x and near_y together (near_z optional), or neither for around the player"));
		}
		double Radius = 150;
		McpGame::ReadNumber(Args, TEXT("radius_m"), Radius);
		double Limit = 40;
		McpGame::ReadNumber(Args, TEXT("limit"), Limit);
		FString ItemFilter;
		Args->TryGetStringField(TEXT("item"), ItemFilter);
		TSet<FString> Kinds;
		const TArray<TSharedPtr<FJsonValue>>* KindValues = nullptr;
		if (Args->TryGetArrayField(TEXT("kinds"), KindValues))
		{
			for (const TSharedPtr<FJsonValue>& V : *KindValues)
			{
				const FString K = V->AsString();
				if (K != TEXT("pickups") && K != TEXT("crashSites") && K != TEXT("creatures") && K != TEXT("vehicles"))
				{
					return McpGame::Error(FString::Printf(TEXT("kinds takes pickups, crashSites, creatures, vehicles; got %s"), *K));
				}
				Kinds.Add(K);
			}
		}
		if (Kinds.Num() == 0)
		{
			Kinds.Add(TEXT("pickups"));
			Kinds.Add(TEXT("crashSites"));
			Kinds.Add(TEXT("creatures"));
			Kinds.Add(TEXT("vehicles"));
		}
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([=, &Result]()
		{
			FVector From(McpGame::ToCm(NX), McpGame::ToCm(NY), McpGame::ToCm(NZ));
			bool bUseZ = bNZ;
			if (!bNX)
			{
				AFGCharacterPlayer* Char = WorldPlayer(World);
				if (!Char)
				{
					Result = McpGame::Error(TEXT("no player: give near_x and near_y"));
					return;
				}
				From = Char->GetActorLocation();
				bUseZ = true;
			}
			const double RadiusCm = McpGame::ToCm(Radius);
			auto InRange = [&](const AActor* A)
			{
				const double D = bUseZ ? FVector::Dist(A->GetActorLocation(), From) : FVector::Dist2D(A->GetActorLocation(), From);
				return D <= RadiusCm;
			};
			auto Dist = [&](const AActor* A)
			{
				return bUseZ ? FVector::Dist(A->GetActorLocation(), From) : FVector::Dist2D(A->GetActorLocation(), From);
			};
			const FString FilterKey = WorldNameKey(ItemFilter);
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetObjectField(TEXT("from"), McpGame::PointToJson(From));
			Out->SetNumberField(TEXT("radius_m"), Radius);

			if (Kinds.Contains(TEXT("pickups")))
			{
				TArray<AFGItemPickup*> Found;
				for (TActorIterator<AFGItemPickup> It(World); It; ++It)
				{
					AFGItemPickup* P = *It;
					if (!IsValid(P) || P->IsPickedUp() || !InRange(P))
					{
						continue;
					}
					if (!FilterKey.IsEmpty() && !WorldNameKey(WorldItemName(P->GetPickupItemClass())).Contains(FilterKey))
					{
						continue;
					}
					Found.Add(P);
				}
				Found.Sort([&](const AFGItemPickup& A, const AFGItemPickup& B) { return Dist(&A) < Dist(&B); });
				TArray<TSharedPtr<FJsonValue>> List;
				for (int32 i = 0; i < Found.Num() && i < (int32)Limit; ++i)
				{
					TSharedRef<FJsonObject> J = WorldBase(Found[i], From, bUseZ);
					J->SetStringField(TEXT("item"), WorldItemName(Found[i]->GetPickupItemClass()));
					J->SetNumberField(TEXT("amount"), Found[i]->GetNumItems());
					List.Add(MakeShared<FJsonValueObject>(J));
				}
				Out->SetNumberField(TEXT("pickupsFound"), Found.Num());
				Out->SetArrayField(TEXT("pickups"), List);
			}

			if (Kinds.Contains(TEXT("crashSites")))
			{
				TArray<AFGDropPod*> Found;
				for (TActorIterator<AFGDropPod> It(World); It; ++It)
				{
					if (IsValid(*It) && InRange(*It))
					{
						Found.Add(*It);
					}
				}
				Found.Sort([&](const AFGDropPod& A, const AFGDropPod& B) { return Dist(&A) < Dist(&B); });
				TArray<TSharedPtr<FJsonValue>> List;
				for (int32 i = 0; i < Found.Num() && i < (int32)Limit; ++i)
				{
					List.Add(MakeShared<FJsonValueObject>(WorldCrashSiteJson(Found[i], From, bUseZ)));
				}
				Out->SetNumberField(TEXT("crashSitesFound"), Found.Num());
				Out->SetArrayField(TEXT("crashSites"), List);
			}

			if (Kinds.Contains(TEXT("creatures")))
			{
				TArray<AFGCreature*> Found;
				for (TActorIterator<AFGCreature> It(World); It; ++It)
				{
					if (IsValid(*It) && InRange(*It))
					{
						Found.Add(*It);
					}
				}
				Found.Sort([&](const AFGCreature& A, const AFGCreature& B) { return Dist(&A) < Dist(&B); });
				TArray<TSharedPtr<FJsonValue>> List;
				for (int32 i = 0; i < Found.Num() && i < (int32)Limit; ++i)
				{
					AFGCreature* C = Found[i];
					TSharedRef<FJsonObject> J = WorldBase(C, From, bUseZ);
					UClass* Family = C->GetCreatureFamily();
					J->SetStringField(TEXT("family"), Family ? Family->GetName() : FString());
					J->SetBoolField(TEXT("enabled"), C->GetIsEnabled());
					J->SetBoolField(TEXT("persistent"), C->IsPersistent());
					if (UFGHealthComponent* HC = C->GetHealthComponent())
					{
						J->SetBoolField(TEXT("dead"), HC->IsDead());
						J->SetNumberField(TEXT("health"), HC->GetCurrentHealth());
						J->SetNumberField(TEXT("maxHealth"), HC->GetMaxHealth());
					}
					List.Add(MakeShared<FJsonValueObject>(J));
				}
				Out->SetNumberField(TEXT("creaturesFound"), Found.Num());
				Out->SetArrayField(TEXT("creatures"), List);
			}

			if (Kinds.Contains(TEXT("vehicles")))
			{
				TArray<AActor*> Found;
				for (TActorIterator<AFGWheeledVehicle> It(World); It; ++It)
				{
					if (IsValid(*It) && InRange(*It))
					{
						Found.Add(*It);
					}
				}
				for (TActorIterator<AFGDroneVehicle> It(World); It; ++It)
				{
					if (IsValid(*It) && InRange(*It))
					{
						Found.Add(*It);
					}
				}
				Found.Sort([&](const AActor& A, const AActor& B) { return Dist(&A) < Dist(&B); });
				TArray<TSharedPtr<FJsonValue>> List;
				for (int32 i = 0; i < Found.Num() && i < (int32)Limit; ++i)
				{
					List.Add(MakeShared<FJsonValueObject>(WorldVehicleJson(Found[i], From, bUseZ)));
				}
				Out->SetNumberField(TEXT("vehiclesFound"), Found.Num());
				Out->SetArrayField(TEXT("vehicles"), List);
			}
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolVehicles(const TSharedPtr<FJsonObject>& Args)
	{
		FString Kind;
		Args->TryGetStringField(TEXT("kind"), Kind);
		if (!Kind.IsEmpty() && Kind != TEXT("wheeled") && Kind != TEXT("drone"))
		{
			return McpGame::Error(TEXT("kind is wheeled or drone (leave it out for both)"));
		}
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, Kind, &Result]()
		{
			AFGCharacterPlayer* Char = WorldPlayer(World);
			const FVector From = Char ? Char->GetActorLocation() : FVector::ZeroVector;
			TArray<TSharedPtr<FJsonValue>> List;
			if (Kind.IsEmpty() || Kind == TEXT("wheeled"))
			{
				for (TActorIterator<AFGWheeledVehicle> It(World); It; ++It)
				{
					if (IsValid(*It))
					{
						List.Add(MakeShared<FJsonValueObject>(WorldVehicleJson(*It, From, true)));
					}
				}
			}
			if (Kind.IsEmpty() || Kind == TEXT("drone"))
			{
				for (TActorIterator<AFGDroneVehicle> It(World); It; ++It)
				{
					if (IsValid(*It))
					{
						List.Add(MakeShared<FJsonValueObject>(WorldVehicleJson(*It, From, true)));
					}
				}
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetNumberField(TEXT("count"), List.Num());
			Out->SetArrayField(TEXT("vehicles"), List);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolDepot(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, &Result]()
		{
			AFGCentralStorageSubsystem* Depot = AFGCentralStorageSubsystem::Get(World);
			if (!Depot)
			{
				Result = McpGame::Error(TEXT("no dimensional depot subsystem"));
				return;
			}
			TArray<FItemAmount> Items;
			Depot->GetAllItemsFromCentralStorage(Items);
			Items.Sort([](const FItemAmount& A, const FItemAmount& B) { return A.Amount > B.Amount; });
			TArray<TSharedPtr<FJsonValue>> List;
			for (const FItemAmount& I : Items)
			{
				TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
				E->SetStringField(TEXT("item"), WorldItemName(I.ItemClass));
				E->SetNumberField(TEXT("amount"), I.Amount);
				E->SetNumberField(TEXT("limit"), Depot->GetCentralStorageItemLimit(I.ItemClass));
				List.Add(MakeShared<FJsonValueObject>(E));
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetBoolField(TEXT("uploaderBuilt"), Depot->IsCentralStorageBuilt());
			Out->SetNumberField(TEXT("uploaders"), Depot->GetCentralStorageContainers().Num());
			Out->SetNumberField(TEXT("stackLimit"), Depot->GetCentralStorageItemStackLimit());
			Out->SetNumberField(TEXT("secondsPerUpload"), Depot->GetCentralStorageTimeToUpload());
			Out->SetArrayField(TEXT("items"), List);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolDepotTransfer(const TSharedPtr<FJsonObject>& Args)
	{
		FString Direction;
		Args->TryGetStringField(TEXT("direction"), Direction);
		if (Direction != TEXT("take") && Direction != TEXT("upload"))
		{
			return McpGame::Error(TEXT("direction is take (depot to player) or upload (player to depot)"));
		}
		FString ItemQuery;
		if (!Args->TryGetStringField(TEXT("item"), ItemQuery) || ItemQuery.IsEmpty())
		{
			return McpGame::Error(TEXT("item is required"));
		}
		double Amount = 0;
		if (!McpGame::ReadNumber(Args, TEXT("amount"), Amount) || Amount < 1)
		{
			return McpGame::Error(TEXT("amount (1 or more) is required"));
		}
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, Direction, ItemQuery, Amount, &Result]()
		{
			AFGCentralStorageSubsystem* Depot = AFGCentralStorageSubsystem::Get(World);
			AFGCharacterPlayer* Char = WorldPlayer(World);
			UFGInventoryComponent* Inv = Char ? Char->GetInventory() : nullptr;
			if (!Depot || !Inv)
			{
				Result = McpGame::Error(!Depot ? TEXT("no dimensional depot subsystem") : TEXT("no player inventory"));
				return;
			}
			const TSubclassOf<UFGItemDescriptor> Item = WorldFindItem(ItemQuery);
			if (!Item)
			{
				Result = McpGame::Error(FString::Printf(TEXT("no item matches %s"), *ItemQuery));
				return;
			}
			const int32 Want = (int32)Amount;
			const int32 DepotBefore = Depot->GetNumItemsFromCentralStorage(Item);
			const int32 PlayerBefore = Inv->GetNumItems(Item);
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetStringField(TEXT("item"), WorldItemName(Item));
			if (Direction == TEXT("take"))
			{
				const int32 Available = FMath::Min(Want, DepotBefore);
				int32 Fits = Available;
				while (Fits > 0 && !Inv->HasEnoughSpaceForStack(FInventoryStack(Fits, Item)))
				{
					Fits = Fits > 50 ? Fits - 50 : Fits - 1;
				}
				if (Fits <= 0)
				{
					Result = McpGame::Error(Available <= 0 ? TEXT("the depot holds none of that item") : TEXT("the player's inventory has no room for that item"));
					return;
				}
				const int32 Removed = Depot->TryRemoveItemsFromCentralStorage(Item, Fits);
				const int32 Added = Inv->AddStack(FInventoryStack(Removed, Item), true);
				Out->SetNumberField(TEXT("removedFromDepot"), Removed);
				Out->SetNumberField(TEXT("addedToPlayer"), Added);
				if (Added < Removed)
				{
					Out->SetNumberField(TEXT("lost"), Removed - Added);
				}
			}
			else
			{
				int32 Guard = 0;
				for (int32 i = 0; i < Inv->GetSizeLinear() && Guard < 1000; ++i)
				{
					FInventoryStack Stack;
					while (Inv->GetStackFromIndex(i, Stack) && Stack.HasItems() && Stack.Item.GetItemClass() == Item
						&& PlayerBefore - Inv->GetNumItems(Item) < Want && Guard++ < 1000)
					{
						const int32 Count = Inv->GetNumItems(Item);
						if (!Depot->UploadItemFromInventoryToCentralStorage(Inv, i) || Inv->GetNumItems(Item) >= Count)
						{
							break;
						}
					}
				}
			}
			Out->SetNumberField(TEXT("depotBefore"), DepotBefore);
			Out->SetNumberField(TEXT("depotAfter"), Depot->GetNumItemsFromCentralStorage(Item));
			Out->SetNumberField(TEXT("playerBefore"), PlayerBefore);
			Out->SetNumberField(TEXT("playerAfter"), Inv->GetNumItems(Item));
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolOpenCrashSite(const TSharedPtr<FJsonObject>& Args)
	{
		FString Path;
		Args->TryGetStringField(TEXT("object"), Path);
		FVector At = FVector::ZeroVector;
		const bool bAt = McpGame::ReadPoint(Args, TEXT(""), At);
		if (Path.IsEmpty() && !bAt)
		{
			return McpGame::Error(TEXT("which crash site: object (a path from nearby) or x, y, z (meters)"));
		}
		double Radius = 30;
		McpGame::ReadNumber(Args, TEXT("radius_m"), Radius);
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, Path, bAt, At, Radius, &Result]()
		{
			AFGDropPod* Pod = nullptr;
			if (!Path.IsEmpty())
			{
				Pod = Cast<AFGDropPod>(StaticFindObject(AFGDropPod::StaticClass(), nullptr, *Path));
			}
			else
			{
				double Best = McpGame::ToCm(Radius);
				for (TActorIterator<AFGDropPod> It(World); It; ++It)
				{
					const double D = FVector::Dist(It->GetActorLocation(), At);
					if (IsValid(*It) && D <= Best)
					{
						Best = D;
						Pod = *It;
					}
				}
			}
			if (!Pod)
			{
				Result = McpGame::Error(TEXT("no crash site found there (only loaded parts of the world are searched)"));
				return;
			}
			AFGCharacterPlayer* Char = WorldPlayer(World);
			if (!Char)
			{
				Result = McpGame::Error(TEXT("no player: the cost is paid from the player's inventory"));
				return;
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetObjectField(TEXT("before"), WorldCrashSiteJson(Pod, Char->GetActorLocation(), true));
			const bool bCan = Pod->CanPlayerOpen(Char);
			Out->SetBoolField(TEXT("playerCouldOpen"), bCan);
			const bool bOpened = Pod->OpenDropPod(Char);
			Out->SetBoolField(TEXT("openCallReturned"), bOpened);
			Out->SetObjectField(TEXT("after"), WorldCrashSiteJson(Pod, Char->GetActorLocation(), true));
			Out->SetStringField(TEXT("next"), TEXT("take the loot with move_items, from_object set to this crash site's object"));
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolRegistrar RegisterWorldTime({
		TEXT("world_time"),
		LR"json({"name":"world_time","description":"The time of day: hours, minutes, daySeconds, normalizedTimeOfDay, isDay, isNight, passedDays, daysSinceLastDeath, dayLengthMinutes, nightLengthMinutes.","inputSchema":{"type":"object","properties":{}}})json",
		&ToolWorldTime});

	FMcpToolRegistrar RegisterSetWorldTime({
		TEXT("set_world_time"),
		LR"json({"name":"set_world_time","description":"Set the time of day and how fast it runs. hour: 0 up to 24 (fractions allowed, 13.5 is 13:30). speed_multiplier: how fast time passes (1 is normal). Returns the time before and after.","inputSchema":{"type":"object","properties":{"hour":{"type":"number"},"speed_multiplier":{"type":"number"}}}})json",
		&ToolSetWorldTime});

	FMcpToolRegistrar RegisterNearby({
		TEXT("nearby"),
		LR"json({"name":"nearby","description":"What lies near a point, nearest first, in the parts of the world that are loaded (around the player): pickups (item lying in the world: item, amount), crashSites (opened, looted, unlockCost, reward, loot), creatures (family, enabled, persistent, dead, health), vehicles (wheeled: speedKmh, hasFuel, fuel, cargo; drones: home, dockedAt, headingTo, cargo). Each has object, class, at and distance_m, and a count found per kind. Args: near_x, near_y (meters; leave both out for around the player), near_z (optional: without it distance is flat), radius_m (default 150), kinds (any of pickups, crashSites, creatures, vehicles; default all), item (pickups only: part of an item name), limit per kind (default 40).","inputSchema":{"type":"object","properties":{"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"kinds":{"type":"array","items":{"type":"string","enum":["pickups","crashSites","creatures","vehicles"]}},"item":{"type":"string"},"limit":{"type":"integer"}}}})json",
		&ToolNearby});

	FMcpToolRegistrar RegisterVehicles({
		TEXT("vehicles"),
		LR"json({"name":"vehicles","description":"Every wheeled vehicle (tractor, truck, explorer and the rest) and drone in the world: object, class, at, distance_m from the player, kind; wheeled: speedKmh, hasFuel, fuel, cargo; drones: home, dockedAt, headingTo (station name or object), cargo. Trains are in list_trains. kind: wheeled or drone (default both).","inputSchema":{"type":"object","properties":{"kind":{"type":"string","enum":["wheeled","drone"]}}}})json",
		&ToolVehicles});

	FMcpToolRegistrar RegisterDepot({
		TEXT("depot"),
		LR"json({"name":"depot","description":"The dimensional depot: uploaderBuilt, uploaders, stackLimit, secondsPerUpload, and items (item, amount, limit), largest first.","inputSchema":{"type":"object","properties":{}}})json",
		&ToolDepot});

	FMcpToolRegistrar RegisterDepotTransfer({
		TEXT("depot_transfer"),
		LR"json({"name":"depot_transfer","description":"Move items between the dimensional depot and the player, at once. direction: take (depot to player, up to what fits in the player's inventory) or upload (player to depot, as the game uploads). item (name), amount. Returns depot and player counts before and after.","inputSchema":{"type":"object","properties":{"direction":{"type":"string","enum":["take","upload"]},"item":{"type":"string"},"amount":{"type":"integer"}},"required":["direction","item","amount"]}})json",
		&ToolDepotTransfer});

	FMcpToolRegistrar RegisterOpenCrashSite({
		TEXT("open_crash_site"),
		LR"json({"name":"open_crash_site","description":"Open a crash site the way the player does, paying its unlock cost from the player's inventory (a power cost needs power connected to it). Given by object (path from nearby) or the nearest to x, y, z within radius_m (default 30); only loaded parts of the world are searched. Returns the crash site before and after, playerCouldOpen and openCallReturned. Take the loot afterwards with move_items.","inputSchema":{"type":"object","properties":{"object":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"}}}})json",
		&ToolOpenCrashSite});
}
