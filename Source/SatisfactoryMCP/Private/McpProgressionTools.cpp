// Progression: the space elevator phase, HUB milestones, MAM research, hard drives and AWESOME
// sink points; and acting on them: choosing and paying milestones, launching the ship, starting
// and claiming research, choosing hard drive rewards, paying the space elevator, unlocking any
// schematic outright.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "FGCharacterPlayer.h"
#include "FGGamePhase.h"
#include "FGGamePhaseManager.h"
#include "FGHardDrive.h"
#include "FGInventoryComponent.h"
#include "FGPlayerController.h"
#include "FGResearchManager.h"
#include "FGResearchTree.h"
#include "FGResearchTreeNode.h"
#include "FGResourceSinkSubsystem.h"
#include "FGSchematic.h"
#include "FGSchematicManager.h"
#include "ItemAmount.h"
#include "Resources/FGItemDescriptor.h"

namespace
{
	struct FSchematicType
	{
		const TCHAR* Name;
		ESchematicType Type;
	};

	const FSchematicType SchematicTypes[] = {
		{TEXT("milestone"), ESchematicType::EST_Milestone},
		{TEXT("mam"), ESchematicType::EST_MAM},
		{TEXT("alternate"), ESchematicType::EST_Alternate},
		{TEXT("harddrive"), ESchematicType::EST_HardDrive},
		{TEXT("sink"), ESchematicType::EST_ResourceSink},
		{TEXT("story"), ESchematicType::EST_Story},
		{TEXT("tutorial"), ESchematicType::EST_Tutorial},
		{TEXT("customization"), ESchematicType::EST_Customization},
		{TEXT("prototype"), ESchematicType::EST_Prototype},
		{TEXT("custom"), ESchematicType::EST_Custom},
		{TEXT("cheat"), ESchematicType::EST_Cheat},
	};

	FString TypeToName(ESchematicType Type)
	{
		for (const FSchematicType& T : SchematicTypes)
		{
			if (T.Type == Type)
			{
				return T.Name;
			}
		}
		return TEXT("other");
	}

	// The MAM tree that holds a schematic; null when none does.
	TSubclassOf<UFGResearchTree> TreeHolding(const AFGResearchManager* Research, TSubclassOf<UFGSchematic> Schematic)
	{
		TArray<TSubclassOf<UFGResearchTree>> Trees;
		Research->GetAllResearchTrees(Trees);
		for (const TSubclassOf<UFGResearchTree>& Tree : Trees)
		{
			if (!Tree)
			{
				continue;
			}
			for (const UFGResearchTreeNode* Node : UFGResearchTree::GetNodes(Tree))
			{
				if (Node && Node->GetNodeSchematic() == Schematic)
				{
					return Tree;
				}
			}
		}
		return nullptr;
	}

	FString ProgressItemName(TSubclassOf<UFGItemDescriptor> Cls)
	{
		return Cls ? UFGItemDescriptor::GetItemName(Cls).ToString() : FString();
	}

	TArray<TSharedPtr<FJsonValue>> AmountsJson(const TArray<FItemAmount>& Amounts)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		for (const FItemAmount& A : Amounts)
		{
			TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
			E->SetStringField(TEXT("item"), ProgressItemName(A.ItemClass));
			E->SetNumberField(TEXT("amount"), A.Amount);
			Out.Add(MakeShared<FJsonValueObject>(E));
		}
		return Out;
	}

	FString ProgressNameKey(const FString& Name)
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

	// A schematic by display name or class name: the exact name (ignoring case, spaces and
	// punctuation) wins, else the shortest name containing the query.
	TSubclassOf<UFGSchematic> FindSchematic(AFGSchematicManager* Mgr, const FString& Query, TArray<FString>& OutNear)
	{
		TArray<TSubclassOf<UFGSchematic>> All;
		Mgr->GetAllSchematics(All);
		const FString Key = ProgressNameKey(Query);
		TSubclassOf<UFGSchematic> Partial = nullptr;
		int32 PartialLen = TNumericLimits<int32>::Max();
		for (const TSubclassOf<UFGSchematic>& S : All)
		{
			if (!S)
			{
				continue;
			}
			const FString Disp = UFGSchematic::GetSchematicDisplayName(S).ToString();
			const FString DispKey = ProgressNameKey(Disp);
			const FString ClassKey = ProgressNameKey(S->GetName());
			if (DispKey == Key || ClassKey == Key)
			{
				return S;
			}
			if (!Key.IsEmpty() && (DispKey.Contains(Key) || ClassKey.Contains(Key)))
			{
				if (OutNear.Num() < 12)
				{
					OutNear.Add(Disp);
				}
				if (Disp.Len() < PartialLen)
				{
					Partial = S;
					PartialLen = Disp.Len();
				}
			}
		}
		return Partial;
	}

	FString SchematicStatus(AFGSchematicManager* Mgr, AFGResearchManager* Research, TSubclassOf<UFGSchematic> S)
	{
		if (Mgr->IsSchematicPurchased(S))
		{
			return TEXT("purchased");
		}
		if (Research && Research->IsResearchBeingConducted(S))
		{
			return TEXT("researching");
		}
		if (Research && Research->IsResearchComplete(S))
		{
			return TEXT("researchedUnclaimed");
		}
		if (Mgr->CanSetAsActiveSchematic(S) || (Research && Research->CanResearchBeInitiated(S)))
		{
			return TEXT("available");
		}
		return TEXT("locked");
	}

	TSharedRef<FJsonObject> SchematicJson(AFGSchematicManager* Mgr, AFGResearchManager* Research, TSubclassOf<UFGSchematic> S)
	{
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetStringField(TEXT("name"), UFGSchematic::GetSchematicDisplayName(S).ToString());
		J->SetStringField(TEXT("class"), S->GetName());
		J->SetStringField(TEXT("type"), TypeToName(UFGSchematic::GetType(S)));
		J->SetNumberField(TEXT("tier"), UFGSchematic::GetTechTier(S));
		J->SetStringField(TEXT("status"), SchematicStatus(Mgr, Research, S));
		J->SetArrayField(TEXT("cost"), AmountsJson(UFGSchematic::GetCost(S)));
		J->SetNumberField(TEXT("seconds"), UFGSchematic::GetTimeToComplete(S));
		return J;
	}

	struct FPlayerBits
	{
		AFGPlayerController* Controller = nullptr;
		AFGCharacterPlayer* Character = nullptr;
		UFGInventoryComponent* Inventory = nullptr;
	};

	FPlayerBits GetPlayerBits(UWorld* World)
	{
		FPlayerBits P;
		P.Controller = Cast<AFGPlayerController>(World->GetFirstPlayerController());
		P.Character = P.Controller ? Cast<AFGCharacterPlayer>(P.Controller->GetPawn()) : nullptr;
		P.Inventory = P.Character ? P.Character->GetInventory() : nullptr;
		return P;
	}

	FMcpToolResult ToolProgression(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, &Result]()
		{
			AFGSchematicManager* Mgr = AFGSchematicManager::Get(World);
			AFGResearchManager* Research = AFGResearchManager::Get(World);
			AFGGamePhaseManager* Phases = AFGGamePhaseManager::Get(World);
			AFGResourceSinkSubsystem* Sink = AFGResourceSinkSubsystem::Get(World);
			if (!Mgr)
			{
				Result = McpGame::Error(TEXT("no schematic manager"));
				return;
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();

			if (Phases)
			{
				TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
				if (UFGGamePhase* Cur = Phases->GetCurrentGamePhase())
				{
					P->SetStringField(TEXT("current"), Cur->mDisplayName.ToString());
				}
				if (UFGGamePhase* Target = Phases->GetTargetGamePhase())
				{
					P->SetStringField(TEXT("target"), Target->mDisplayName.ToString());
				}
				TArray<FRemainingPhaseCost> Remaining;
				Phases->GetRemainingPhaseCosts(Remaining);
				TArray<TSharedPtr<FJsonValue>> Costs;
				for (const FRemainingPhaseCost& C : Remaining)
				{
					TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
					E->SetStringField(TEXT("item"), ProgressItemName(C.ItemClass));
					E->SetNumberField(TEXT("total"), C.TotalCost);
					E->SetNumberField(TEXT("remaining"), C.RemainingCost);
					Costs.Add(MakeShared<FJsonValueObject>(E));
				}
				P->SetArrayField(TEXT("remainingCost"), Costs);
				Out->SetObjectField(TEXT("spaceElevator"), P);
			}

			TSharedRef<FJsonObject> Hub = MakeShared<FJsonObject>();
			if (const TSubclassOf<UFGSchematic> Active = Mgr->GetActiveSchematic())
			{
				TSharedRef<FJsonObject> A = SchematicJson(Mgr, Research, Active);
				A->SetArrayField(TEXT("remaining"), AmountsJson(Mgr->GetRemainingCostFor(Active)));
				A->SetBoolField(TEXT("paidOff"), Mgr->IsSchematicPaidOff(Active));
				Hub->SetObjectField(TEXT("activeMilestone"), A);
			}
			Hub->SetBoolField(TEXT("shipAtHub"), Mgr->IsShipAtTradingPost());
			Hub->SetNumberField(TEXT("secondsUntilShipReturns"), Mgr->GetTimeUntilShipReturn());
			Out->SetObjectField(TEXT("hub"), Hub);

			if (Research)
			{
				TSharedRef<FJsonObject> R = MakeShared<FJsonObject>();
				TArray<TSharedPtr<FJsonValue>> Ongoing;
				TArray<TSubclassOf<UFGSchematic>> All;
				Mgr->GetAllSchematics(All);
				for (const TSubclassOf<UFGSchematic>& S : All)
				{
					if (S && (Research->IsResearchBeingConducted(S) || (Research->IsResearchComplete(S) && !Mgr->IsSchematicPurchased(S))))
					{
						TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
						E->SetStringField(TEXT("name"), UFGSchematic::GetSchematicDisplayName(S).ToString());
						E->SetStringField(TEXT("class"), S->GetName());
						E->SetNumberField(TEXT("secondsLeft"), Research->GetOngoingResearchTimeLeft(S));
						E->SetBoolField(TEXT("readyToClaim"), Research->IsResearchComplete(S));
						Ongoing.Add(MakeShared<FJsonValueObject>(E));
					}
				}
				R->SetArrayField(TEXT("ongoing"), Ongoing);
				TArray<TSubclassOf<UFGSchematic>> Done;
				Research->GetAllCompletedResearch(Done);
				R->SetNumberField(TEXT("completed"), Done.Num());

				TArray<UFGHardDrive*> Drives;
				Research->GetUnclaimedHardDrives(Drives);
				TArray<TSharedPtr<FJsonValue>> DriveList;
				for (UFGHardDrive* D : Drives)
				{
					if (!D)
					{
						continue;
					}
					TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
					E->SetStringField(TEXT("object"), D->GetPathName());
					TArray<TSubclassOf<UFGSchematic>> Choices;
					D->GetSchematics(Choices);
					TArray<TSharedPtr<FJsonValue>> ChoiceList;
					for (const TSubclassOf<UFGSchematic>& C : Choices)
					{
						if (C)
						{
							ChoiceList.Add(MakeShared<FJsonValueString>(UFGSchematic::GetSchematicDisplayName(C).ToString()));
						}
					}
					E->SetArrayField(TEXT("choices"), ChoiceList);
					E->SetBoolField(TEXT("canReroll"), D->HasReroll() && D->CanReroll());
					DriveList.Add(MakeShared<FJsonValueObject>(E));
				}
				R->SetArrayField(TEXT("unclaimedHardDrives"), DriveList);
				Out->SetObjectField(TEXT("research"), R);
			}

			if (Sink)
			{
				TSharedRef<FJsonObject> S = MakeShared<FJsonObject>();
				S->SetNumberField(TEXT("points"), (double)Sink->GetNumTotalPoints(EResourceSinkTrack::RST_Default));
				S->SetNumberField(TEXT("explorationPoints"), (double)Sink->GetNumTotalPoints(EResourceSinkTrack::RST_Exploration));
				S->SetNumberField(TEXT("couponsToPrint"), Sink->GetNumCoupons());
				S->SetNumberField(TEXT("pointsToNextCoupon"), (double)Sink->GetNumPointsToNextCoupon(EResourceSinkTrack::RST_Default));
				S->SetNumberField(TEXT("progressToNextCoupon"), Sink->GetProgressionTowardsNextCoupon(EResourceSinkTrack::RST_Default));
				Out->SetObjectField(TEXT("sink"), S);
			}

			TSharedRef<FJsonObject> Counts = MakeShared<FJsonObject>();
			for (const FSchematicType& T : SchematicTypes)
			{
				TArray<TSubclassOf<UFGSchematic>> OfType;
				Mgr->GetAllSchematicsOfType(T.Type, OfType);
				if (OfType.Num() == 0)
				{
					continue;
				}
				int32 Bought = 0;
				for (const TSubclassOf<UFGSchematic>& S : OfType)
				{
					Bought += (S && Mgr->IsSchematicPurchased(S)) ? 1 : 0;
				}
				TSharedRef<FJsonObject> C = MakeShared<FJsonObject>();
				C->SetNumberField(TEXT("purchased"), Bought);
				C->SetNumberField(TEXT("total"), OfType.Num());
				Counts->SetObjectField(T.Name, C);
			}
			Out->SetObjectField(TEXT("schematicCounts"), Counts);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolSchematics(const TSharedPtr<FJsonObject>& Args)
	{
		FString TypeName = TEXT("milestone");
		Args->TryGetStringField(TEXT("type"), TypeName);
		FString Status = TEXT("all");
		Args->TryGetStringField(TEXT("status"), Status);
		FString Filter;
		Args->TryGetStringField(TEXT("filter"), Filter);
		double Limit = 60;
		McpGame::ReadNumber(Args, TEXT("limit"), Limit);
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, TypeName, Status, Filter, Limit, &Result]()
		{
			AFGSchematicManager* Mgr = AFGSchematicManager::Get(World);
			AFGResearchManager* Research = AFGResearchManager::Get(World);
			if (!Mgr)
			{
				Result = McpGame::Error(TEXT("no schematic manager"));
				return;
			}
			TArray<TSubclassOf<UFGSchematic>> All;
			if (TypeName == TEXT("all"))
			{
				Mgr->GetAllSchematics(All);
			}
			else
			{
				bool bKnown = false;
				for (const FSchematicType& T : SchematicTypes)
				{
					if (TypeName == T.Name)
					{
						Mgr->GetAllSchematicsOfType(T.Type, All);
						bKnown = true;
					}
				}
				if (!bKnown)
				{
					Result = McpGame::Error(TEXT("type is one of milestone, mam, alternate, harddrive, sink, story, tutorial, customization, prototype, custom, cheat, all"));
					return;
				}
			}
			All.Sort([](const TSubclassOf<UFGSchematic>& A, const TSubclassOf<UFGSchematic>& B)
			{
				const int32 TA = UFGSchematic::GetTechTier(A);
				const int32 TB = UFGSchematic::GetTechTier(B);
				return TA != TB ? TA < TB : UFGSchematic::GetSchematicDisplayName(A).ToString() < UFGSchematic::GetSchematicDisplayName(B).ToString();
			});
			TArray<TSharedPtr<FJsonValue>> List;
			int32 Matched = 0;
			for (const TSubclassOf<UFGSchematic>& S : All)
			{
				if (!S)
				{
					continue;
				}
				const FString Disp = UFGSchematic::GetSchematicDisplayName(S).ToString();
				if (!Filter.IsEmpty() && !Disp.Contains(Filter, ESearchCase::IgnoreCase) && !S->GetName().Contains(Filter, ESearchCase::IgnoreCase))
				{
					continue;
				}
				if (Status != TEXT("all") && SchematicStatus(Mgr, Research, S) != Status)
				{
					continue;
				}
				++Matched;
				if (List.Num() < (int32)Limit)
				{
					List.Add(MakeShared<FJsonValueObject>(SchematicJson(Mgr, Research, S)));
				}
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetNumberField(TEXT("matched"), Matched);
			Out->SetArrayField(TEXT("schematics"), List);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolProgress(const TSharedPtr<FJsonObject>& Args)
	{
		FString Action;
		if (!Args->TryGetStringField(TEXT("action"), Action) || Action.IsEmpty())
		{
			return McpGame::Error(TEXT("action required"));
		}
		FString SchematicName;
		Args->TryGetStringField(TEXT("schematic"), SchematicName);
		FString DrivePath;
		Args->TryGetStringField(TEXT("hard_drive"), DrivePath);
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, Action, SchematicName, DrivePath, &Result]()
		{
			AFGSchematicManager* Mgr = AFGSchematicManager::Get(World);
			AFGResearchManager* Research = AFGResearchManager::Get(World);
			AFGGamePhaseManager* Phases = AFGGamePhaseManager::Get(World);
			const FPlayerBits Player = GetPlayerBits(World);
			if (!Mgr || !Player.Controller || !Player.Character || !Player.Inventory)
			{
				Result = McpGame::Error(TEXT("no schematic manager or no local player"));
				return;
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetStringField(TEXT("action"), Action);

			TSubclassOf<UFGSchematic> Schematic = nullptr;
			if (!SchematicName.IsEmpty())
			{
				TArray<FString> Near;
				Schematic = FindSchematic(Mgr, SchematicName, Near);
				if (!Schematic)
				{
					Result = McpGame::Error(FString::Printf(TEXT("no schematic matched '%s'"), *SchematicName));
					return;
				}
				Out->SetStringField(TEXT("schematic"), UFGSchematic::GetSchematicDisplayName(Schematic).ToString());
				if (Near.Num() > 1)
				{
					TArray<TSharedPtr<FJsonValue>> NearList;
					for (const FString& N : Near)
					{
						NearList.Add(MakeShared<FJsonValueString>(N));
					}
					Out->SetArrayField(TEXT("alsoMatched"), NearList);
				}
			}
			auto NeedSchematic = [&Result, &Schematic]()
			{
				if (!Schematic)
				{
					Result = McpGame::Error(TEXT("this action needs schematic"));
					return false;
				}
				return true;
			};

			if (Action == TEXT("set_milestone"))
			{
				if (!NeedSchematic()) return;
				const bool bCould = Mgr->CanSetAsActiveSchematic(Schematic);
				Out->SetBoolField(TEXT("set"), Mgr->SetActiveSchematic(Schematic));
				Out->SetBoolField(TEXT("gameAllowed"), bCould);
			}
			else if (Action == TEXT("pay_milestone"))
			{
				const TSubclassOf<UFGSchematic> Target = Schematic ? Schematic : Mgr->GetActiveSchematic();
				if (!Target)
				{
					Result = McpGame::Error(TEXT("no active milestone; give schematic"));
					return;
				}
				const TArray<FItemAmount> Before = Mgr->GetRemainingCostFor(Target);
				TArray<FItemAmount> Pay;
				for (const FItemAmount& R : Before)
				{
					const int32 Have = Player.Inventory->GetNumItems(R.ItemClass);
					if (FMath::Min(Have, R.Amount) > 0)
					{
						Pay.Add(FItemAmount(R.ItemClass, FMath::Min(Have, R.Amount)));
					}
				}
				Mgr->PayOffOnSchematic(Target, Pay);
				const TArray<FItemAmount> After = Mgr->GetRemainingCostFor(Target);
				// Take from the player exactly what the milestone's remaining cost went down by.
				TArray<FItemAmount> Paid;
				for (const FItemAmount& B : Before)
				{
					int32 Left = 0;
					for (const FItemAmount& A : After)
					{
						if (A.ItemClass == B.ItemClass)
						{
							Left = A.Amount;
						}
					}
					if (B.Amount - Left > 0)
					{
						Player.Inventory->Remove(B.ItemClass, B.Amount - Left);
						Paid.Add(FItemAmount(B.ItemClass, B.Amount - Left));
					}
				}
				Out->SetStringField(TEXT("milestone"), UFGSchematic::GetSchematicDisplayName(Target).ToString());
				Out->SetArrayField(TEXT("paid"), AmountsJson(Paid));
				Out->SetArrayField(TEXT("remaining"), AmountsJson(After));
				Out->SetBoolField(TEXT("paidOff"), Mgr->IsSchematicPaidOff(Target));
			}
			else if (Action == TEXT("launch"))
			{
				const TSubclassOf<UFGSchematic> Active = Mgr->GetActiveSchematic();
				if (!Active || !Mgr->IsSchematicPaidOff(Active))
				{
					Result = McpGame::Error(TEXT("the active milestone is not paid off"));
					return;
				}
				Mgr->LaunchShip(Player.Character);
				Out->SetStringField(TEXT("launched"), UFGSchematic::GetSchematicDisplayName(Active).ToString());
				Out->SetNumberField(TEXT("secondsUntilShipReturns"), Mgr->GetTimeUntilShipReturn());
			}
			else if (Action == TEXT("unlock"))
			{
				if (!NeedSchematic()) return;
				const bool bWas = Mgr->IsSchematicPurchased(Schematic);
				Mgr->GiveAccessToSchematic(Schematic, Player.Character);
				Out->SetBoolField(TEXT("wasPurchased"), bWas);
				Out->SetBoolField(TEXT("purchased"), Mgr->IsSchematicPurchased(Schematic));
			}
			else if (Action == TEXT("start_research"))
			{
				if (!NeedSchematic()) return;
				if (!Research)
				{
					Result = McpGame::Error(TEXT("no research manager"));
					return;
				}
				// Only a hard drive is researched outside a tree: the game crashes when any other
				// research finishes without the tree that started it.
				const TSubclassOf<UFGResearchTree> Tree = TreeHolding(Research, Schematic);
				if (!Tree && UFGSchematic::GetType(Schematic) != ESchematicType::EST_HardDrive)
				{
					Result = McpGame::Error(TEXT("no MAM research tree holds this schematic"));
					return;
				}
				if (Tree)
				{
					Out->SetStringField(TEXT("tree"), UFGResearchTree::GetDisplayName(Tree).ToString());
					if (!Research->IsResesearchTreeUnlocked(Tree))
					{
						Result = McpGame::Error(FString::Printf(TEXT("the MAM tree '%s' is not unlocked yet"), *UFGResearchTree::GetDisplayName(Tree).ToString()));
						return;
					}
				}
				Out->SetBoolField(TEXT("gameAllowed"), Research->CanResearchBeInitiated(Schematic));
				Out->SetBoolField(TEXT("playerCanAfford"), Research->CanAffordResearch(Player.Inventory, Schematic));
				Research->InitiateResearch(Player.Controller, Schematic, Tree);
				Out->SetBoolField(TEXT("researching"), Research->IsResearchBeingConducted(Schematic));
				Out->SetNumberField(TEXT("secondsLeft"), Research->GetOngoingResearchTimeLeft(Schematic));
			}
			else if (Action == TEXT("claim_research"))
			{
				if (!NeedSchematic()) return;
				if (!Research)
				{
					Result = McpGame::Error(TEXT("no research manager"));
					return;
				}
				Out->SetBoolField(TEXT("wasComplete"), Research->IsResearchComplete(Schematic));
				Research->ClaimResearchResults(Player.Controller, Schematic);
				Out->SetBoolField(TEXT("purchased"), Mgr->IsSchematicPurchased(Schematic));
			}
			else if (Action == TEXT("claim_hard_drive") || Action == TEXT("reroll_hard_drive"))
			{
				UFGHardDrive* Drive = DrivePath.IsEmpty() ? nullptr : FindObject<UFGHardDrive>(nullptr, *DrivePath);
				if (!Drive)
				{
					Result = McpGame::Error(TEXT("hard_drive (an object path from progression) required"));
					return;
				}
				if (Action == TEXT("reroll_hard_drive"))
				{
					Drive->Reroll(Player.Controller);
				}
				else
				{
					if (!NeedSchematic()) return;
					Drive->ClaimSchematic(Player.Controller, Schematic);
					Out->SetBoolField(TEXT("purchased"), Mgr->IsSchematicPurchased(Schematic));
				}
				TArray<TSubclassOf<UFGSchematic>> Choices;
				Drive->GetSchematics(Choices);
				TArray<TSharedPtr<FJsonValue>> ChoiceList;
				for (const TSubclassOf<UFGSchematic>& C : Choices)
				{
					if (C)
					{
						ChoiceList.Add(MakeShared<FJsonValueString>(UFGSchematic::GetSchematicDisplayName(C).ToString()));
					}
				}
				Out->SetArrayField(TEXT("choicesNow"), ChoiceList);
			}
			else if (Action == TEXT("pay_space_elevator"))
			{
				if (!Phases)
				{
					Result = McpGame::Error(TEXT("no game phase manager"));
					return;
				}
				TArray<FRemainingPhaseCost> Remaining;
				Phases->GetRemainingPhaseCosts(Remaining);
				TArray<FItemAmount> Paid;
				for (const FRemainingPhaseCost& R : Remaining)
				{
					const int32 Offer = FMath::Min(Player.Inventory->GetNumItems(R.ItemClass), R.RemainingCost);
					if (Offer <= 0)
					{
						continue;
					}
					const int32 Took = Phases->PayOffOnTargetGamePhase(FItemAmount(R.ItemClass, Offer));
					if (Took > 0)
					{
						Player.Inventory->Remove(R.ItemClass, Took);
						Paid.Add(FItemAmount(R.ItemClass, Took));
					}
				}
				Out->SetArrayField(TEXT("paid"), AmountsJson(Paid));
				TArray<FRemainingPhaseCost> Left;
				Phases->GetRemainingPhaseCosts(Left);
				TArray<FItemAmount> LeftAmounts;
				for (const FRemainingPhaseCost& R : Left)
				{
					LeftAmounts.Add(FItemAmount(R.ItemClass, R.RemainingCost));
				}
				Out->SetArrayField(TEXT("remaining"), AmountsJson(LeftAmounts));
			}
			else
			{
				Result = McpGame::Error(TEXT("action is one of set_milestone, pay_milestone, launch, unlock, start_research, claim_research, claim_hard_drive, reroll_hard_drive, pay_space_elevator"));
				return;
			}
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolRegistrar RegisterProgression({
		TEXT("progression"),
		LR"json({"name":"progression","description":"Where the game stands: spaceElevator (current and target phase, remaining cost per item), hub (active milestone with cost, remaining and paidOff; whether the ship is at the HUB and seconds until it returns), research (ongoing and ready-to-claim MAM research with seconds left, completed count, unclaimed hard drives with their choices), sink (AWESOME points, exploration points, coupons waiting to print, points and progress to the next coupon), and schematicCounts (purchased/total per type).","inputSchema":{"type":"object","properties":{}}})json",
		&ToolProgression});

	FMcpToolRegistrar RegisterSchematics({
		TEXT("schematics"),
		LR"json({"name":"schematics","description":"Schematics (milestones, MAM research, alternates and the rest) by tier then name: name, class, type, tier, status (purchased, available, researching, researchedUnclaimed, locked), cost, seconds. Args: type (milestone [default], mam, alternate, harddrive, sink, story, tutorial, customization, prototype, custom, cheat, all), status (one of the statuses, or all [default]), filter (part of the name or class), limit (default 60). Returns matched (the full count) and schematics.","inputSchema":{"type":"object","properties":{"type":{"type":"string"},"status":{"type":"string"},"filter":{"type":"string"},"limit":{"type":"integer"}}}})json",
		&ToolSchematics});

	FMcpToolRegistrar RegisterProgress({
		TEXT("progress"),
		LR"json({"name":"progress","description":"Act on progression as the player. action: set_milestone (schematic: choose the HUB's active milestone), pay_milestone (pay the active milestone, or schematic, from the player's inventory as far as it goes; takes exactly what was paid), launch (send the ship once the active milestone is paid off), unlock (schematic: give it outright, as if bought), start_research (schematic: start MAM research in the tree that holds it; reports the tree, whether the game allowed it and whether the player could afford it), claim_research (schematic), claim_hard_drive (hard_drive object path from progression, schematic: the chosen reward), reroll_hard_drive (hard_drive), pay_space_elevator (pay the current space elevator phase from the player's inventory as far as it goes). schematic matches display or class names ignoring case and punctuation; the exact name wins, else the shortest containing it.","inputSchema":{"type":"object","properties":{"action":{"type":"string","enum":["set_milestone","pay_milestone","launch","unlock","start_research","claim_research","claim_hard_drive","reroll_hard_drive","pay_space_elevator"]},"schematic":{"type":"string"},"hard_drive":{"type":"string"}},"required":["action"]}})json",
		&ToolProgress});
}
