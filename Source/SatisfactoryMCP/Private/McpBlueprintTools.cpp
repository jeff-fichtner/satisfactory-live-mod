// The session's saved blueprints as the game has them loaded: name, size, cost and whether
// their recipes are unlocked; and re-reading the session's blueprint folder so files written
// there while the game runs show up. Placing one is build's blueprint argument.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "FGBlueprintSubsystem.h"
#include "FGFactoryBlueprintTypes.h"
#include "Resources/FGItemDescriptor.h"

namespace
{
	FMcpToolResult ToolBlueprints(const TSharedPtr<FJsonObject>& Args)
	{
		FString Filter;
		Args->TryGetStringField(TEXT("filter"), Filter);
		double Limit = 50;
		McpGame::ReadNumber(Args, TEXT("limit"), Limit);
		bool bRefresh = false;
		Args->TryGetBoolField(TEXT("refresh"), bRefresh);
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, Filter, Limit, bRefresh, &Result]()
		{
			AFGBlueprintSubsystem* Blueprints = AFGBlueprintSubsystem::Get(World);
			if (!Blueprints)
			{
				Result = McpGame::Error(TEXT("no blueprint subsystem"));
				return;
			}
			if (bRefresh)
			{
				Blueprints->RefreshBlueprintsAndDescriptors();
			}
			TArray<UFGBlueprintDescriptor*> All;
			AFGBlueprintSubsystem::GetBlueprintDescriptors(All, World);
			All.RemoveAll([&Filter](const UFGBlueprintDescriptor* D)
			{
				return !D || (!Filter.IsEmpty() && !D->GetBlueprintNameAsString().Contains(Filter));
			});
			All.Sort([](const UFGBlueprintDescriptor& A, const UFGBlueprintDescriptor& B)
			{
				return A.GetBlueprintNameAsString() < B.GetBlueprintNameAsString();
			});
			TArray<TSharedPtr<FJsonValue>> List;
			for (int32 i = 0; i < All.Num() && i < (int32)Limit; ++i)
			{
				UFGBlueprintDescriptor* D = All[i];
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("name"), D->GetBlueprintNameAsString());
				const FIntVector Dim = D->GetDimensionsOnInstance();
				TSharedRef<FJsonObject> DimJ = MakeShared<FJsonObject>();
				DimJ->SetNumberField(TEXT("x"), Dim.X);
				DimJ->SetNumberField(TEXT("y"), Dim.Y);
				DimJ->SetNumberField(TEXT("z"), Dim.Z);
				J->SetObjectField(TEXT("dimensions"), DimJ);
				J->SetBoolField(TEXT("recipesUnlocked"), D->GetRecipeRequirementsAreMet());
				TArray<FItemAmount> Cost;
				D->GetBlueprintCost(Cost);
				TArray<TSharedPtr<FJsonValue>> CostList;
				for (const FItemAmount& C : Cost)
				{
					TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
					E->SetStringField(TEXT("item"), C.ItemClass ? UFGItemDescriptor::GetItemName(C.ItemClass).ToString() : FString());
					E->SetNumberField(TEXT("amount"), C.Amount);
					CostList.Add(MakeShared<FJsonValueObject>(E));
				}
				J->SetArrayField(TEXT("cost"), CostList);
				List.Add(MakeShared<FJsonValueObject>(J));
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetStringField(TEXT("folder"), Blueprints->GetSessionBlueprintPath());
			Out->SetNumberField(TEXT("matched"), All.Num());
			Out->SetArrayField(TEXT("blueprints"), List);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolRegistrar RegisterBlueprints({
		TEXT("blueprints"),
		LR"json({"name":"blueprints","description":"The session's saved blueprints as the game has them loaded, by name: dimensions (blueprint designer cells), recipesUnlocked, cost (item, amount); plus the session's blueprint folder and how many matched. Place one with build's blueprint argument. refresh: true re-reads the folder first, so blueprint files written there while the game runs appear. filter: part of a name (case-sensitive); limit (default 50).","inputSchema":{"type":"object","properties":{"filter":{"type":"string"},"limit":{"type":"integer"},"refresh":{"type":"boolean"}}}})json",
		&ToolBlueprints});
}
