// AWESOME Shop: read the coupons and buy shop items through the shop building's own purchase,
// which checks the price and what is already bought, takes the coupons from the player's
// inventory and unlocks the items. Coupons the sink has earned but not printed are printed into
// the player's inventory first, as the coupon terminal does.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Buildables/FGBuildableResourceSinkShop.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGCharacterPlayer.h"
#include "FGInventoryComponent.h"
#include "FGResourceSinkSubsystem.h"
#include "FGSchematic.h"
#include "FGSchematicManager.h"
#include "GameFramework/PlayerController.h"
#include "ItemAmount.h"
#include "Resources/FGItemDescriptor.h"

namespace
{
	FString ShopName(TSubclassOf<UFGSchematic> Schematic)
	{
		return UFGSchematic::GetSchematicDisplayName(Schematic).ToString();
	}

	FString ClassNameNoSuffix(TSubclassOf<UFGSchematic> Schematic)
	{
		FString Name = Schematic->GetName();
		Name.RemoveFromEnd(TEXT("_C"));
		return Name;
	}

	int32 CouponCost(TSubclassOf<UFGSchematic> Schematic, TSubclassOf<UFGItemDescriptor> Coupon)
	{
		int32 Total = 0;
		for (const FItemAmount& Cost : UFGSchematic::GetCost(Schematic))
		{
			if (Cost.ItemClass == Coupon)
			{
				Total += Cost.Amount;
			}
		}
		return Total;
	}

	// Finds the shop item a name means: the display name or the class name, either exactly
	// (ignoring case) or, failing that, as the one item that contains it.
	TSubclassOf<UFGSchematic> FindShopItem(const TArray<TSubclassOf<UFGSchematic>>& Items, const FString& Query, FString& OutError)
	{
		FString Wanted = Query.TrimStartAndEnd();
		Wanted.RemoveFromEnd(TEXT("_C"));
		for (const TSubclassOf<UFGSchematic>& Item : Items)
		{
			if (ShopName(Item).Equals(Wanted, ESearchCase::IgnoreCase) || ClassNameNoSuffix(Item).Equals(Wanted, ESearchCase::IgnoreCase))
			{
				return Item;
			}
		}
		TArray<TSubclassOf<UFGSchematic>> Partial;
		for (const TSubclassOf<UFGSchematic>& Item : Items)
		{
			if (ShopName(Item).Contains(Wanted, ESearchCase::IgnoreCase) || ClassNameNoSuffix(Item).Contains(Wanted, ESearchCase::IgnoreCase))
			{
				Partial.Add(Item);
			}
		}
		if (Partial.Num() == 1)
		{
			return Partial[0];
		}
		if (Partial.Num() > 1)
		{
			TArray<FString> Names;
			for (const TSubclassOf<UFGSchematic>& Item : Partial)
			{
				Names.Add(ShopName(Item));
			}
			OutError = FString::Printf(TEXT("\"%s\" matches several shop items: %s"), *Query, *FString::Join(Names, TEXT(", ")));
			return nullptr;
		}
		OutError = FString::Printf(TEXT("no shop item named \"%s\""), *Query);
		return nullptr;
	}

	TArray<TSharedPtr<FJsonValue>> InventoryToJson(const UFGInventoryComponent* Inventory)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		if (!Inventory)
		{
			return Out;
		}
		TArray<FInventoryStack> Stacks;
		Inventory->GetInventoryStacks(Stacks);
		for (const FInventoryStack& Stack : Stacks)
		{
			if (!Stack.HasItems())
			{
				continue;
			}
			const TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
			Obj->SetStringField(TEXT("item"), UFGItemDescriptor::GetItemName(Stack.Item.GetItemClass()).ToString());
			Obj->SetNumberField(TEXT("count"), Stack.NumItems);
			Out.Add(MakeShared<FJsonValueObject>(Obj));
		}
		return Out;
	}

	FMcpToolResult ToolShopBuy(const TSharedPtr<FJsonObject>& Args)
	{
		TArray<FString> Queries;
		const TArray<TSharedPtr<FJsonValue>>* ItemsField = nullptr;
		if (Args.IsValid() && Args->TryGetArrayField(TEXT("items"), ItemsField))
		{
			for (const TSharedPtr<FJsonValue>& Value : *ItemsField)
			{
				FString Name;
				if (Value.IsValid() && Value->TryGetString(Name) && !Name.TrimStartAndEnd().IsEmpty())
				{
					Queries.Add(Name);
				}
			}
		}
		bool bDry = false;
		bool bPrint = true;
		if (Args.IsValid())
		{
			Args->TryGetBoolField(TEXT("dry_run"), bDry);
			Args->TryGetBoolField(TEXT("print"), bPrint);
		}

		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([&]()
		{
			APlayerController* PC = World->GetFirstPlayerController();
			AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
			UFGInventoryComponent* PlayerInv = Char ? Char->GetInventory() : nullptr;
			AFGResourceSinkSubsystem* Sink = AFGResourceSinkSubsystem::Get(World);
			AFGSchematicManager* Manager = AFGSchematicManager::Get(World);
			if (!PlayerInv || !Sink || !Manager)
			{
				Result = McpGame::Error(TEXT("no player inventory, resource sink or schematic manager (is a game loaded and the player alive?)"));
				return;
			}
			const TSubclassOf<UFGItemDescriptor> Coupon = Sink->GetCouponClass();
			if (!Coupon)
			{
				Result = McpGame::Error(TEXT("the resource sink has no coupon item"));
				return;
			}

			// The shop nearest the player; its pickup slots receive any items bought.
			AFGBuildableResourceSinkShop* Shop = nullptr;
			double Best = TNumericLimits<double>::Max();
			for (TActorIterator<AFGBuildableResourceSinkShop> It(World); It; ++It)
			{
				const double D = FVector::DistSquared(It->GetActorLocation(), Char->GetActorLocation());
				if (D < Best)
				{
					Best = D;
					Shop = *It;
				}
			}

			const int32 HeldBefore = PlayerInv->GetNumItems(Coupon);
			const int32 WaitingBefore = Sink->GetNumCoupons();
			const TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetBoolField(TEXT("dryRun"), bDry);
			Out->SetNumberField(TEXT("couponsHeld"), HeldBefore);
			Out->SetNumberField(TEXT("couponsWaitingToPrint"), WaitingBefore);
			Out->SetBoolField(TEXT("shopBuilt"), Shop != nullptr);
			if (Shop)
			{
				Out->SetObjectField(TEXT("shopAt"), McpGame::PointToJson(Shop->GetActorLocation()));
			}
			if (Queries.Num() == 0)
			{
				Result = McpGame::Ok(Out);
				return;
			}

			TArray<TSubclassOf<UFGSchematic>> Available;
			Manager->GetAvailableSchematicsOfTypes({ESchematicType::EST_ResourceSink}, Available);
			TArray<TSubclassOf<UFGSchematic>> AllShop;
			Manager->GetAllSchematicsOfType(ESchematicType::EST_ResourceSink, AllShop);

			TArray<TSubclassOf<UFGSchematic>> ToBuy;
			TArray<TSharedPtr<FJsonValue>> Planned;
			int32 Total = 0;
			for (const FString& Query : Queries)
			{
				FString Error;
				TSubclassOf<UFGSchematic> Item = FindShopItem(Available, Query, Error);
				if (!Item)
				{
					FString Ignored;
					if (TSubclassOf<UFGSchematic> Locked = FindShopItem(AllShop, Query, Ignored))
					{
						Error = FString::Printf(TEXT("\"%s\" is not in the shop yet (its unlock condition is not met)"), *ShopName(Locked));
					}
					Result = McpGame::Error(Error);
					return;
				}
				if (Manager->IsSchematicPurchased(Item, PC) && !UFGSchematic::IsRepeatPurchasesAllowed(Item))
				{
					Result = McpGame::Error(FString::Printf(TEXT("\"%s\" is already bought"), *ShopName(Item)));
					return;
				}
				if (ToBuy.Contains(Item))
				{
					Result = McpGame::Error(FString::Printf(TEXT("\"%s\" is listed twice"), *ShopName(Item)));
					return;
				}
				const int32 Cost = CouponCost(Item, Coupon);
				Total += Cost;
				ToBuy.Add(Item);
				const TSharedRef<FJsonObject> Line = MakeShared<FJsonObject>();
				Line->SetStringField(TEXT("item"), ShopName(Item));
				Line->SetStringField(TEXT("schematic"), Item->GetName());
				Line->SetNumberField(TEXT("coupons"), Cost);
				Planned.Add(MakeShared<FJsonValueObject>(Line));
			}

			const int32 ToPrint = bPrint ? FMath::Clamp(Total - HeldBefore, 0, WaitingBefore) : 0;
			Out->SetArrayField(TEXT("items"), Planned);
			Out->SetNumberField(TEXT("totalCoupons"), Total);
			Out->SetNumberField(TEXT("toPrint"), ToPrint);
			const bool bAffordable = HeldBefore + ToPrint >= Total;
			Out->SetBoolField(TEXT("affordable"), bAffordable);
			if (!Shop)
			{
				Result = McpGame::Error(TEXT("no AWESOME Shop is built; the purchase goes through one"));
				return;
			}
			if (!Shop->CanInventoryFitPlannedPurchase(ToBuy))
			{
				Result = McpGame::Error(TEXT("the shop's pickup slots are too full for the items these purchases give; empty them first"));
				return;
			}
			if (bDry)
			{
				Result = McpGame::Ok(Out);
				return;
			}
			if (!bAffordable)
			{
				Result = McpGame::Error(FString::Printf(TEXT("not enough coupons: %d needed, %d held and %d waiting to print%s"),
					Total, HeldBefore, WaitingBefore, bPrint ? TEXT("") : TEXT(" (print is off)")));
				return;
			}

			int32 Printed = 0;
			if (ToPrint > 0)
			{
				const FInventoryStack Stack(ToPrint, Coupon);
				if (!PlayerInv->HasEnoughSpaceForStack(Stack))
				{
					Result = McpGame::Error(TEXT("no room in the player's inventory for the coupons to print"));
					return;
				}
				const int32 Removed = Sink->RemoveResourceSinkCoupons(ToPrint);
				Printed = PlayerInv->AddStack(FInventoryStack(Removed, Coupon), true);
				if (Printed < Removed)
				{
					// What did not fit goes back to the sink, still waiting to print.
					Sink->AddResourceSinkCoupons(Removed - Printed, false);
				}
			}

			const bool bBought = Shop->PurchaseResourceSinkSchematics(PlayerInv, ToBuy);
			const int32 HeldAfter = PlayerInv->GetNumItems(Coupon);
			Out->SetBoolField(TEXT("bought"), bBought);
			Out->SetNumberField(TEXT("printed"), Printed);
			Out->SetNumberField(TEXT("couponsSpent"), HeldBefore + Printed - HeldAfter);
			Out->SetNumberField(TEXT("couponsHeldAfter"), HeldAfter);
			Out->SetNumberField(TEXT("couponsWaitingAfter"), Sink->GetNumCoupons());
			Out->SetArrayField(TEXT("shopPickup"), InventoryToJson(Shop->GetShopInventory()));
			if (!bBought)
			{
				Out->SetStringField(TEXT("error"), TEXT("the shop refused the purchase; any printed coupons stay in the player's inventory"));
				Result = McpGame::Ok(Out);
				Result.bIsError = true;
				return;
			}
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolRegistrar RegisterShopBuy({
		TEXT("shop_buy"),
		LR"json({"name":"shop_buy","description":"Buy AWESOME Shop items with FICSIT Coupons through the shop building's own purchase: it checks the price and what is already bought, takes the coupons from the player's inventory and unlocks the items; items a purchase gives go to the shop's pickup slots. items: shop item names (display or class name, e.g. \"Modern Railing\"). Coupons the sink has earned but not printed are printed into the player's inventory first, as many as the purchase needs (print: false to use only coupons held). dry_run reports the plan and cost without buying. With no items it reports the coupons held and waiting to print.","inputSchema":{"type":"object","properties":{"items":{"type":"array","items":{"type":"string"}},"print":{"type":"boolean"},"dry_run":{"type":"boolean"}}}})json",
		&ToolShopBuy});
}
