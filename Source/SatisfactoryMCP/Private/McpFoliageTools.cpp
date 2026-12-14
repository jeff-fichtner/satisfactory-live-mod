// Foliage: clear trees, bushes and plants from a footprint the way the game does under a new
// building, so the cut is kept in the save like a chainsaw cut.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "FGFoliageRemovalSubsystem.h"
#include "GameFramework/PlayerController.h"

namespace
{
	// A box centred on x,y (turned by yaw), half_x by half_y, within z_range_m of z. Only foliage
	// the game marks removable goes; the rest is counted as kept.
	FMcpToolResult ToolClearFoliage(const TSharedPtr<FJsonObject>& Args)
	{
		FVector Center;
		if (!McpGame::ReadPoint(Args, FString(), Center))
		{
			return McpGame::Error(TEXT("arguments x,y,z (meters) required"));
		}
		double HalfX = 4, HalfY = 4, Yaw = 0, ZRange = 15;
		McpGame::ReadNumber(Args, TEXT("half_x"), HalfX);
		McpGame::ReadNumber(Args, TEXT("half_y"), HalfY);
		McpGame::ReadNumber(Args, TEXT("yaw"), Yaw);
		McpGame::ReadNumber(Args, TEXT("z_range_m"), ZRange);
		bool bDry = false;
		Args->TryGetBoolField(TEXT("dry_run"), bDry);

		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([&]()
		{
			AFGFoliageRemovalSubsystem* Sub = AFGFoliageRemovalSubsystem::Get(World);
			if (!Sub)
			{
				Result = McpGame::Error(TEXT("no foliage removal subsystem"));
				return;
			}
			APlayerController* PC = World->GetFirstPlayerController();
			const double Radius = McpGame::ToCm(FMath::Sqrt(HalfX * HalfX + HalfY * HalfY + ZRange * ZRange));
			TMap<UHierarchicalInstancedStaticMeshComponent*, TArray<int32>> Found;
			Sub->GetFoliageWithinRadius(Center, Radius, Found);

			// World offsets are turned into the box's own axes before the extent test.
			const double Rad = FMath::DegreesToRadians(-Yaw);
			const double C = FMath::Cos(Rad);
			const double S = FMath::Sin(Rad);
			int32 Removed = 0;
			int32 Kept = 0;
			TMap<FString, int32> ByMesh;
			for (const TPair<UHierarchicalInstancedStaticMeshComponent*, TArray<int32>>& Kv : Found)
			{
				UHierarchicalInstancedStaticMeshComponent* Hism = Kv.Key;
				if (!Hism)
				{
					continue;
				}
				TArray<int32> Ids;
				for (const int32 Id : Kv.Value)
				{
					FTransform T;
					if (!Hism->GetInstanceTransform(Id, T, true))
					{
						continue;
					}
					const FVector D = T.GetLocation() - Center;
					const double LX = D.X * C - D.Y * S;
					const double LY = D.X * S + D.Y * C;
					if (FMath::Abs(LX) <= McpGame::ToCm(HalfX) && FMath::Abs(LY) <= McpGame::ToCm(HalfY) && FMath::Abs(D.Z) <= McpGame::ToCm(ZRange))
					{
						Ids.Add(Id);
					}
				}
				if (Ids.Num() == 0)
				{
					continue;
				}
				if (!AFGFoliageRemovalSubsystem::IsRemovable(Sub->GetFoliageType(Hism)))
				{
					Kept += Ids.Num();
					continue;
				}
				const UStaticMesh* Mesh = Hism->GetStaticMesh();
				ByMesh.FindOrAdd(Mesh ? Mesh->GetName() : TEXT("?")) += Ids.Num();
				Removed += Ids.Num();
				if (!bDry)
				{
					// Highest index first, so earlier removals never shift a later id.
					Ids.Sort([](const int32 A, const int32 B) { return A > B; });
					Sub->RemoveFoliageInstances(PC, Hism, Ids);
				}
			}

			const TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetBoolField(TEXT("dryRun"), bDry);
			Out->SetNumberField(TEXT("removed"), Removed);
			Out->SetNumberField(TEXT("keptNotRemovable"), Kept);
			const TSharedRef<FJsonObject> Meshes = MakeShared<FJsonObject>();
			for (const TPair<FString, int32>& Kv : ByMesh)
			{
				Meshes->SetNumberField(Kv.Key, Kv.Value);
			}
			Out->SetObjectField(TEXT("byMesh"), Meshes);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolRegistrar RegisterClearFoliage({
		TEXT("clear_foliage"),
		LR"json({"name":"clear_foliage","description":"Clear trees, bushes and plants from a footprint, as the game does under a new building, recorded in the save like a chainsaw cut. A box centred on x,y (meters), half_x by half_y (default 4 each), turned by yaw (degrees), counting foliage whose root is within z_range_m (default 15) of z. Only foliage the game marks removable goes. dry_run reports what would go.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"half_x":{"type":"number"},"half_y":{"type":"number"},"yaw":{"type":"number"},"z_range_m":{"type":"number"},"dry_run":{"type":"boolean"}},"required":["x","y","z"]}})json",
		&ToolClearFoliage});
}
