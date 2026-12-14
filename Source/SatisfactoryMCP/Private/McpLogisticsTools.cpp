// Logistics: every inventory of the player or a building, moving items between them, what is
// on belts and in pipes, and the settings of smart splitters, priority mergers and pumps/valves.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Buildables/FGBuildable.h"
#include "Buildables/FGBuildableConveyorBase.h"
#include "Buildables/FGBuildableMergerPriority.h"
#include "Buildables/FGBuildablePipeline.h"
#include "Buildables/FGBuildablePipelinePump.h"
#include "Buildables/FGBuildableSplitterSmart.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGCharacterPlayer.h"
#include "FGConveyorItem.h"
#include "FGFluidIntegrantInterface.h"
#include "FGInventoryComponent.h"
#include "GameFramework/PlayerController.h"
#include "Resources/FGItemDescriptor.h"
#include "UObject/UObjectIterator.h"

namespace
{
	FString LogisticsItemName(TSubclassOf<UFGItemDescriptor> Cls)
	{
		return Cls ? UFGItemDescriptor::GetItemName(Cls).ToString() : FString();
	}

	FString LogisticsNameKey(const FString& Name)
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
	TSubclassOf<UFGItemDescriptor> LogisticsFindItem(const FString& Query)
	{
		const FString Key = LogisticsNameKey(Query);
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
			const FString Disp = LogisticsItemName(Cls);
			const FString DispKey = LogisticsNameKey(Disp);
			const FString ClassKey = LogisticsNameKey(Cls->GetName());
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

	TSharedRef<FJsonObject> LogisticsInventoryJson(UFGInventoryComponent* Inv)
	{
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetStringField(TEXT("name"), Inv->GetName());
		J->SetNumberField(TEXT("slots"), Inv->GetSizeLinear());
		TArray<TSharedPtr<FJsonValue>> Items;
		TMap<FString, int32> Totals;
		for (int32 i = 0; i < Inv->GetSizeLinear(); ++i)
		{
			FInventoryStack Stack;
			if (!Inv->GetStackFromIndex(i, Stack) || !Stack.HasItems())
			{
				continue;
			}
			const FString Name = LogisticsItemName(Stack.Item.GetItemClass());
			TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
			E->SetNumberField(TEXT("slot"), i);
			E->SetStringField(TEXT("item"), Name);
			E->SetNumberField(TEXT("amount"), Stack.NumItems);
			Items.Add(MakeShared<FJsonValueObject>(E));
			Totals.FindOrAdd(Name) += Stack.NumItems;
		}
		J->SetArrayField(TEXT("items"), Items);
		TArray<TSharedPtr<FJsonValue>> TotalList;
		for (const TPair<FString, int32>& T : Totals)
		{
			TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
			E->SetStringField(TEXT("item"), T.Key);
			E->SetNumberField(TEXT("amount"), T.Value);
			TotalList.Add(MakeShared<FJsonValueObject>(E));
		}
		J->SetArrayField(TEXT("totals"), TotalList);
		return J;
	}

	// The actor named by Prefix: Prefix + "object" ("player" or an object path), or the nearest
	// actor with an inventory to Prefix + x,y,z within Prefix + "radius_m" (default 5), optionally
	// of a class containing Prefix + "class".
	AActor* LogisticsResolveActor(UWorld* World, const TSharedPtr<FJsonObject>& Args, const FString& Prefix, FString& OutError)
	{
		FString Object;
		Args->TryGetStringField(Prefix + TEXT("object"), Object);
		if (Object.Equals(TEXT("player"), ESearchCase::IgnoreCase))
		{
			APlayerController* PC = World->GetFirstPlayerController();
			AActor* Pawn = PC ? PC->GetPawn() : nullptr;
			if (!Pawn)
			{
				OutError = TEXT("no local player");
			}
			return Pawn;
		}
		if (!Object.IsEmpty())
		{
			AActor* A = FindObject<AActor>(nullptr, *Object);
			if (!A)
			{
				OutError = FString::Printf(TEXT("no actor %s"), *Object);
			}
			return A;
		}
		FVector At;
		if (!McpGame::ReadPoint(Args, Prefix, At))
		{
			OutError = FString::Printf(TEXT("give %sobject (\"player\" or an object path) or %sx,%sy,%sz"), *Prefix, *Prefix, *Prefix, *Prefix);
			return nullptr;
		}
		double Radius = 5;
		McpGame::ReadNumber(Args, *(Prefix + TEXT("radius_m")), Radius);
		FString Filter;
		Args->TryGetStringField(Prefix + TEXT("class"), Filter);
		AActor* Best = nullptr;
		double BestD = McpGame::ToCm(Radius) * McpGame::ToCm(Radius);
		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			AFGBuildable* B = *It;
			if (!IsValid(B) || B->GetIsLightweightTemporary())
			{
				continue;
			}
			if (!Filter.IsEmpty() && !B->GetClass()->GetName().Contains(Filter, ESearchCase::IgnoreCase))
			{
				continue;
			}
			const double D = FVector::DistSquared(B->GetActorLocation(), At);
			if (D > BestD || !B->FindComponentByClass<UFGInventoryComponent>())
			{
				continue;
			}
			BestD = D;
			Best = B;
		}
		if (!Best)
		{
			OutError = TEXT("no building with an inventory there");
		}
		return Best;
	}

	// One inventory of an actor: by component name, else the player's main inventory, else the
	// actor's only inventory.
	UFGInventoryComponent* LogisticsResolveInventory(AActor* Actor, const FString& Name, FString& OutError)
	{
		TArray<UFGInventoryComponent*> All;
		Actor->GetComponents<UFGInventoryComponent>(All);
		if (!Name.IsEmpty())
		{
			for (UFGInventoryComponent* Inv : All)
			{
				if (Inv->GetName().Equals(Name, ESearchCase::IgnoreCase))
				{
					return Inv;
				}
			}
		}
		else if (AFGCharacterPlayer* Char = Cast<AFGCharacterPlayer>(Actor))
		{
			return Char->GetInventory();
		}
		else if (All.Num() == 1)
		{
			return All[0];
		}
		FString Names;
		for (UFGInventoryComponent* Inv : All)
		{
			Names += (Names.IsEmpty() ? TEXT("") : TEXT(", ")) + Inv->GetName();
		}
		OutError = FString::Printf(TEXT("%s: name the inventory, one of: %s"), *Actor->GetClass()->GetName(), *Names);
		return nullptr;
	}

	FMcpToolResult ToolListInventories(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, Args, &Result]()
		{
			FString Error;
			AActor* Actor = LogisticsResolveActor(World, Args, TEXT(""), Error);
			if (!Actor)
			{
				Result = McpGame::Error(Error);
				return;
			}
			TArray<UFGInventoryComponent*> All;
			Actor->GetComponents<UFGInventoryComponent>(All);
			TArray<TSharedPtr<FJsonValue>> List;
			for (UFGInventoryComponent* Inv : All)
			{
				List.Add(MakeShared<FJsonValueObject>(LogisticsInventoryJson(Inv)));
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetStringField(TEXT("object"), Actor->GetPathName());
			Out->SetStringField(TEXT("class"), Actor->GetClass()->GetName());
			Out->SetObjectField(TEXT("at"), McpGame::PointToJson(Actor->GetActorLocation()));
			Out->SetArrayField(TEXT("inventories"), List);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolMoveItems(const TSharedPtr<FJsonObject>& Args)
	{
		FString ItemQuery;
		Args->TryGetStringField(TEXT("item"), ItemQuery);
		double Amount = -1;
		McpGame::ReadNumber(Args, TEXT("amount"), Amount);
		FString FromInvName, ToInvName;
		Args->TryGetStringField(TEXT("from_inventory"), FromInvName);
		Args->TryGetStringField(TEXT("to_inventory"), ToInvName);
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([=, &Result]()
		{
			FString Error;
			AActor* FromActor = LogisticsResolveActor(World, Args, TEXT("from_"), Error);
			AActor* ToActor = FromActor ? LogisticsResolveActor(World, Args, TEXT("to_"), Error) : nullptr;
			UFGInventoryComponent* From = FromActor ? LogisticsResolveInventory(FromActor, FromInvName, Error) : nullptr;
			UFGInventoryComponent* To = (From && ToActor) ? LogisticsResolveInventory(ToActor, ToInvName, Error) : nullptr;
			if (!From || !To)
			{
				Result = McpGame::Error(Error);
				return;
			}
			TSubclassOf<UFGItemDescriptor> Only = nullptr;
			if (!ItemQuery.IsEmpty())
			{
				Only = LogisticsFindItem(ItemQuery);
				if (!Only)
				{
					Result = McpGame::Error(FString::Printf(TEXT("no item matched '%s'"), *ItemQuery));
					return;
				}
			}
			// Slot by slot, so each stack keeps its own item state; whatever the destination
			// cannot take stays where it was.
			int32 Left = Amount < 0 ? TNumericLimits<int32>::Max() : (int32)Amount;
			TMap<FString, int32> Moved;
			for (int32 i = 0; i < From->GetSizeLinear() && Left > 0; ++i)
			{
				FInventoryStack Stack;
				if (!From->GetStackFromIndex(i, Stack) || !Stack.HasItems())
				{
					continue;
				}
				if (Only && Stack.Item.GetItemClass() != Only)
				{
					continue;
				}
				Stack.NumItems = FMath::Min(Stack.NumItems, Left);
				const int32 Added = To->AddStack(Stack, true);
				if (Added > 0)
				{
					From->RemoveFromIndex(i, Added);
					Left -= Added;
					Moved.FindOrAdd(LogisticsItemName(Stack.Item.GetItemClass())) += Added;
				}
			}
			TArray<TSharedPtr<FJsonValue>> MovedList;
			for (const TPair<FString, int32>& M : Moved)
			{
				TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
				E->SetStringField(TEXT("item"), M.Key);
				E->SetNumberField(TEXT("amount"), M.Value);
				MovedList.Add(MakeShared<FJsonValueObject>(E));
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetArrayField(TEXT("moved"), MovedList);
			TSharedRef<FJsonObject> F = LogisticsInventoryJson(From);
			F->SetStringField(TEXT("object"), FromActor->GetPathName());
			TSharedRef<FJsonObject> T = LogisticsInventoryJson(To);
			T->SetStringField(TEXT("object"), ToActor->GetPathName());
			Out->SetObjectField(TEXT("from"), F);
			Out->SetObjectField(TEXT("to"), T);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	TSharedRef<FJsonObject> LogisticsBaseJson(AActor* A, const FVector& From)
	{
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetStringField(TEXT("object"), A->GetPathName());
		J->SetStringField(TEXT("class"), A->GetClass()->GetName());
		J->SetObjectField(TEXT("at"), McpGame::PointToJson(A->GetActorLocation()));
		J->SetNumberField(TEXT("distance_m"), McpGame::ToMeters(FVector::Dist(A->GetActorLocation(), From)));
		return J;
	}

	TSharedPtr<FJsonObject> LogisticsDetailJson(AFGBuildable* B, const FVector& From)
	{
		if (AFGBuildableConveyorBase* Belt = Cast<AFGBuildableConveyorBase>(B))
		{
			TSharedRef<FJsonObject> J = LogisticsBaseJson(B, From);
			J->SetStringField(TEXT("kind"), Belt->GetIsConveyorLift() ? TEXT("lift") : TEXT("belt"));
			J->SetNumberField(TEXT("lengthM"), McpGame::ToMeters(Belt->GetLength()));
			J->SetNumberField(TEXT("speed"), Belt->GetSpeed());
			J->SetBoolField(TEXT("stalled"), Belt->IsStalled());
			TArray<FConveyorBeltItem*> Items;
			Belt->GetConveyorBeltItems(Items);
			TMap<FString, int32> Counts;
			for (const FConveyorBeltItem* I : Items)
			{
				if (I)
				{
					Counts.FindOrAdd(LogisticsItemName(I->Item.GetItemClass())) += 1;
				}
			}
			J->SetNumberField(TEXT("itemsOnBelt"), Items.Num());
			TSharedRef<FJsonObject> C = MakeShared<FJsonObject>();
			for (const TPair<FString, int32>& P : Counts)
			{
				C->SetNumberField(P.Key, P.Value);
			}
			J->SetObjectField(TEXT("byItem"), C);
			return J;
		}
		if (AFGBuildablePipeline* Pipe = Cast<AFGBuildablePipeline>(B))
		{
			TSharedRef<FJsonObject> J = LogisticsBaseJson(B, From);
			J->SetStringField(TEXT("kind"), TEXT("pipe"));
			J->SetStringField(TEXT("fluid"), LogisticsItemName(Pipe->GetFluidDescriptor()));
			if (const FFluidBox* Box = Pipe->GetFluidBox())
			{
				J->SetNumberField(TEXT("contentM3"), Box->Content);
				J->SetNumberField(TEXT("maxContentM3"), Box->MaxContent);
				J->SetNumberField(TEXT("flowThroughM3PerMin"), Box->FlowThrough * 60.0);
				J->SetNumberField(TEXT("flowLimitM3PerMin"), Box->FlowLimit * 60.0);
			}
			J->SetNumberField(TEXT("indicatorFlowM3PerMin"), Pipe->GetIndicatorFlow() * 60.0);
			return J;
		}
		if (AFGBuildablePipelinePump* Pump = Cast<AFGBuildablePipelinePump>(B))
		{
			TSharedRef<FJsonObject> J = LogisticsBaseJson(B, From);
			J->SetStringField(TEXT("kind"), TEXT("pump"));
			const float Limit = Pump->GetUserFlowLimit();
			J->SetNumberField(TEXT("userFlowLimitM3PerMin"), Limit < 0 ? -1.0 : Limit * 60.0);
			J->SetNumberField(TEXT("maxHeadLiftM"), Pump->GetMaxHeadLift());
			return J;
		}
		if (AFGBuildableSplitterSmart* Smart = Cast<AFGBuildableSplitterSmart>(B))
		{
			TSharedRef<FJsonObject> J = LogisticsBaseJson(B, From);
			J->SetStringField(TEXT("kind"), TEXT("smartSplitter"));
			TArray<TSharedPtr<FJsonValue>> Rules;
			for (const FSplitterSortRule& R : Smart->GetSortRules())
			{
				TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
				E->SetStringField(TEXT("item"), LogisticsItemName(R.ItemClass));
				E->SetNumberField(TEXT("output"), R.OutputIndex);
				Rules.Add(MakeShared<FJsonValueObject>(E));
			}
			J->SetArrayField(TEXT("rules"), Rules);
			J->SetNumberField(TEXT("maxRules"), Smart->GetMaxNumSortRules());
			return J;
		}
		if (AFGBuildableMergerPriority* Merger = Cast<AFGBuildableMergerPriority>(B))
		{
			TSharedRef<FJsonObject> J = LogisticsBaseJson(B, From);
			J->SetStringField(TEXT("kind"), TEXT("priorityMerger"));
			TArray<TSharedPtr<FJsonValue>> Pr;
			for (const int32 P : Merger->GetInputPriorities())
			{
				Pr.Add(MakeShared<FJsonValueNumber>(P));
			}
			J->SetArrayField(TEXT("inputPriorities"), Pr);
			return J;
		}
		return nullptr;
	}

	FMcpToolResult ToolLogisticsDetails(const TSharedPtr<FJsonObject>& Args)
	{
		FVector At;
		if (!McpGame::ReadPoint(Args, TEXT("near_"), At))
		{
			return McpGame::Error(TEXT("near_x, near_y, near_z (meters) required"));
		}
		double Radius = 10;
		McpGame::ReadNumber(Args, TEXT("radius_m"), Radius);
		double Limit = 20;
		McpGame::ReadNumber(Args, TEXT("limit"), Limit);
		FString Kind;
		Args->TryGetStringField(TEXT("kind"), Kind);
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, At, Radius, Limit, Kind, &Result]()
		{
			TArray<TPair<double, TSharedPtr<FJsonObject>>> Found;
			const double R2 = McpGame::ToCm(Radius) * McpGame::ToCm(Radius);
			for (TActorIterator<AFGBuildable> It(World); It; ++It)
			{
				AFGBuildable* B = *It;
				if (!IsValid(B) || B->GetIsLightweightTemporary())
				{
					continue;
				}
				const double D = FVector::DistSquared(B->GetActorLocation(), At);
				if (D > R2)
				{
					continue;
				}
				TSharedPtr<FJsonObject> J = LogisticsDetailJson(B, At);
				if (!J.IsValid())
				{
					continue;
				}
				if (!Kind.IsEmpty() && J->GetStringField(TEXT("kind")) != Kind)
				{
					continue;
				}
				Found.Add({D, J});
			}
			Found.Sort([](const TPair<double, TSharedPtr<FJsonObject>>& A, const TPair<double, TSharedPtr<FJsonObject>>& B) { return A.Key < B.Key; });
			TArray<TSharedPtr<FJsonValue>> List;
			for (int32 i = 0; i < Found.Num() && i < (int32)Limit; ++i)
			{
				List.Add(MakeShared<FJsonValueObject>(Found[i].Value));
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetNumberField(TEXT("matched"), Found.Num());
			Out->SetArrayField(TEXT("pieces"), List);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolSetLogistics(const TSharedPtr<FJsonObject>& Args)
	{
		const TArray<TSharedPtr<FJsonValue>>* RulesArr = nullptr;
		const bool bRules = Args->TryGetArrayField(TEXT("rules"), RulesArr);
		const TArray<TSharedPtr<FJsonValue>>* PrioArr = nullptr;
		const bool bPrio = Args->TryGetArrayField(TEXT("priorities"), PrioArr);
		double FlowLimit = 0;
		const bool bFlow = McpGame::ReadNumber(Args, TEXT("flow_limit_m3_per_min"), FlowLimit);
		if (!bRules && !bPrio && !bFlow)
		{
			return McpGame::Error(TEXT("nothing to set: give rules (smart splitter), priorities (priority merger) or flow_limit_m3_per_min (pump or valve)"));
		}
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([=, &Result]()
		{
			FString Error;
			AFGBuildable* B = nullptr;
			FString Object;
			Args->TryGetStringField(TEXT("object"), Object);
			FVector At;
			if (!Object.IsEmpty())
			{
				B = FindObject<AFGBuildable>(nullptr, *Object);
			}
			else if (McpGame::ReadPoint(Args, TEXT(""), At))
			{
				double Radius = 5;
				McpGame::ReadNumber(Args, TEXT("radius_m"), Radius);
				double BestD = McpGame::ToCm(Radius) * McpGame::ToCm(Radius);
				for (TActorIterator<AFGBuildable> It(World); It; ++It)
				{
					const bool bFits = (bRules && It->IsA<AFGBuildableSplitterSmart>()) || (bPrio && It->IsA<AFGBuildableMergerPriority>()) || (bFlow && It->IsA<AFGBuildablePipelinePump>());
					const double D = FVector::DistSquared(It->GetActorLocation(), At);
					if (IsValid(*It) && bFits && D <= BestD)
					{
						BestD = D;
						B = *It;
					}
				}
			}
			else
			{
				Result = McpGame::Error(TEXT("which piece: object (a path from logistics_details) or x, y, z (meters)"));
				return;
			}
			if (!IsValid(B))
			{
				Result = McpGame::Error(TEXT("no matching piece found there"));
				return;
			}
			const TSharedPtr<FJsonObject> Before = LogisticsDetailJson(B, B->GetActorLocation());
			if (bRules)
			{
				AFGBuildableSplitterSmart* Smart = Cast<AFGBuildableSplitterSmart>(B);
				if (!Smart)
				{
					Result = McpGame::Error(TEXT("rules are for smart and programmable splitters"));
					return;
				}
				TArray<FSplitterSortRule> NewRules;
				for (const TSharedPtr<FJsonValue>& V : *RulesArr)
				{
					const TSharedPtr<FJsonObject>* RO = nullptr;
					if (!V->TryGetObject(RO))
					{
						continue;
					}
					FString ItemName;
					(*RO)->TryGetStringField(TEXT("item"), ItemName);
					double Output = 0;
					(*RO)->TryGetNumberField(TEXT("output"), Output);
					TSubclassOf<UFGItemDescriptor> Item = LogisticsFindItem(ItemName);
					if (!Item)
					{
						Result = McpGame::Error(FString::Printf(TEXT("no item matched '%s' (the special ones are Any, None, Overflow, Any Undefined)"), *ItemName));
						return;
					}
					NewRules.Add(FSplitterSortRule(Item, (int32)Output));
				}
				while (Smart->GetNumSortRules() > 0)
				{
					Smart->RemoveSortRuleAt(Smart->GetNumSortRules() - 1);
				}
				for (const FSplitterSortRule& R : NewRules)
				{
					Smart->AddSortRule(R);
				}
			}
			if (bPrio)
			{
				AFGBuildableMergerPriority* Merger = Cast<AFGBuildableMergerPriority>(B);
				if (!Merger)
				{
					Result = McpGame::Error(TEXT("priorities are for priority mergers"));
					return;
				}
				TArray<int32> Pr;
				for (const TSharedPtr<FJsonValue>& V : *PrioArr)
				{
					Pr.Add((int32)V->AsNumber());
				}
				if (Pr.Num() != Merger->GetInputPriorities().Num())
				{
					Result = McpGame::Error(FString::Printf(TEXT("give one priority per input: this merger has %d"), Merger->GetInputPriorities().Num()));
					return;
				}
				Merger->SetInputPriorities(Pr);
			}
			if (bFlow)
			{
				AFGBuildablePipelinePump* Pump = Cast<AFGBuildablePipelinePump>(B);
				if (!Pump)
				{
					Result = McpGame::Error(TEXT("flow_limit_m3_per_min is for pumps and valves"));
					return;
				}
				Pump->SetUserFlowLimit(FlowLimit < 0 ? -1.f : (float)(FlowLimit / 60.0));
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetObjectField(TEXT("before"), Before);
			Out->SetObjectField(TEXT("after"), LogisticsDetailJson(B, B->GetActorLocation()));
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolRegistrar RegisterListInventories({
		TEXT("list_inventories"),
		LR"json({"name":"list_inventories","description":"Every inventory of the player or of a building, by component name (a storage's, a machine's input and output, a generator's fuel, a machine's shard slots, the player's own and equipment): slots, items per slot and totals. Args: object (\"player\" or an object path) or x,y,z (meters: the nearest building with an inventory within radius_m, default 5; class narrows it).","inputSchema":{"type":"object","properties":{"object":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"class":{"type":"string"}}}})json",
		&ToolListInventories});

	FMcpToolRegistrar RegisterMoveItems({
		TEXT("move_items"),
		LR"json({"name":"move_items","description":"Move items between any two inventories: the player's and any building's. From: from_object (\"player\" or a path) or from_x,from_y,from_z (nearest building with an inventory within from_radius_m, default 5; from_class narrows it), from_inventory (a component name from list_inventories; the player's main inventory or the building's only one by default). To: the same with to_. item (a name: only that item; default every item), amount (default all). Whatever the destination cannot take stays. Returns moved and both inventories after.","inputSchema":{"type":"object","properties":{"from_object":{"type":"string"},"from_x":{"type":"number"},"from_y":{"type":"number"},"from_z":{"type":"number"},"from_radius_m":{"type":"number"},"from_class":{"type":"string"},"from_inventory":{"type":"string"},"to_object":{"type":"string"},"to_x":{"type":"number"},"to_y":{"type":"number"},"to_z":{"type":"number"},"to_radius_m":{"type":"number"},"to_class":{"type":"string"},"to_inventory":{"type":"string"},"item":{"type":"string"},"amount":{"type":"integer"}}}})json",
		&ToolMoveItems});

	FMcpToolRegistrar RegisterLogisticsDetails({
		TEXT("logistics_details"),
		LR"json({"name":"logistics_details","description":"Belts, lifts, pipes, pumps/valves, smart splitters and priority mergers near a point, nearest first. Belts and lifts: length, speed (the game's belt speed value), stalled, items on it by type. Pipes: fluid, content and capacity (m3), flow through and flow limit (m3/min). Pumps and valves: the set flow limit (m3/min, -1 = fully open), head lift. Smart splitters: rules (item, output index), max rules. Priority mergers: input priorities. Args: near_x,near_y,near_z (meters, required), radius_m (default 10), kind (belt, lift, pipe, pump, smartSplitter, priorityMerger), limit (default 20).","inputSchema":{"type":"object","properties":{"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"kind":{"type":"string"},"limit":{"type":"integer"}},"required":["near_x","near_y","near_z"]}})json",
		&ToolLogisticsDetails});

	FMcpToolRegistrar RegisterSetLogistics({
		TEXT("set_logistics"),
		LR"json({"name":"set_logistics","description":"Set a smart or programmable splitter's rules, a priority merger's input priorities, or a pump's or valve's flow limit. The piece: object (path from logistics_details) or the nearest fitting piece to x,y,z within radius_m (default 5). rules: [{item, output}] replaces all rules (item names include the special Any, None, Overflow, Any Undefined; output is the output index). priorities: one number per input. flow_limit_m3_per_min: -1 opens it fully. Returns before and after.","inputSchema":{"type":"object","properties":{"object":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"rules":{"type":"array","items":{"type":"object","properties":{"item":{"type":"string"},"output":{"type":"integer"}}}},"priorities":{"type":"array","items":{"type":"integer"}},"flow_limit_m3_per_min":{"type":"number"}}}})json",
		&ToolSetLogistics});
}
