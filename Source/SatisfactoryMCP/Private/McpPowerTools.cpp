// Power grids: every circuit's capacity, production, use, batteries and fuse; every switch with
// its state, name and priority; and turning switches, setting priorities and names, resetting fuses.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Buildables/FGBuildableCircuitSwitch.h"
#include "Buildables/FGBuildablePriorityPowerSwitch.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGBuildingTagInterface.h"
#include "FGPowerCircuit.h"
#include "UObject/UObjectIterator.h"

namespace
{
	TSharedRef<FJsonObject> CircuitJson(UFGPowerCircuit* C)
	{
		FPowerCircuitStats Stats;
		C->GetStats(Stats);
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetNumberField(TEXT("id"), C->GetCircuitID());
		J->SetNumberField(TEXT("groupId"), C->GetCircuitGroupID());
		J->SetNumberField(TEXT("connections"), C->GetComponents().Num());
		J->SetBoolField(TEXT("hasPower"), C->HasPower());
		J->SetBoolField(TEXT("fuseTriggered"), C->IsFuseTriggered());
		J->SetNumberField(TEXT("capacityMW"), Stats.PowerProductionCapacity);
		J->SetNumberField(TEXT("producedMW"), Stats.PowerProduced);
		J->SetNumberField(TEXT("consumedMW"), Stats.PowerConsumed);
		J->SetNumberField(TEXT("maxConsumptionMW"), Stats.MaximumPowerConsumption);
		J->SetNumberField(TEXT("boostProducedMW"), Stats.BoostProduced);
		TSharedRef<FJsonObject> Bat = MakeShared<FJsonObject>();
		Bat->SetNumberField(TEXT("storedMWh"), C->GetBatterySumPowerStore());
		Bat->SetNumberField(TEXT("capacityMWh"), C->GetBatterySumPowerStoreCapacity());
		Bat->SetNumberField(TEXT("inMW"), C->GetBatterySumPowerInput());
		Bat->SetNumberField(TEXT("outMW"), C->GetBatterySumPowerOutput());
		Bat->SetNumberField(TEXT("secondsToEmpty"), C->GetTimeToBatteriesEmpty());
		Bat->SetNumberField(TEXT("secondsToFull"), C->GetTimeToBatteriesFull());
		J->SetObjectField(TEXT("batteries"), Bat);
		return J;
	}

	TSharedRef<FJsonObject> SwitchJson(AFGBuildableCircuitSwitch* S)
	{
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetStringField(TEXT("object"), S->GetPathName());
		J->SetStringField(TEXT("class"), S->GetClass()->GetName());
		J->SetObjectField(TEXT("at"), McpGame::PointToJson(S->GetActorLocation()));
		J->SetBoolField(TEXT("on"), S->IsSwitchOn());
		J->SetStringField(TEXT("name"), IFGBuildingTagInterface::Execute_GetBuildingTag(S));
		J->SetNumberField(TEXT("circuitA"), S->GetCircuitID0());
		J->SetNumberField(TEXT("circuitB"), S->GetCircuitID1());
		if (AFGBuildablePriorityPowerSwitch* P = Cast<AFGBuildablePriorityPowerSwitch>(S))
		{
			J->SetNumberField(TEXT("priority"), P->GetPriority());
		}
		return J;
	}

	FMcpToolResult ToolPowerGrids(const TSharedPtr<FJsonObject>& Args)
	{
		double MinConnections = 2;
		McpGame::ReadNumber(Args, TEXT("min_connections"), MinConnections);
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, MinConnections, &Result]()
		{
			TArray<UFGPowerCircuit*> Circuits;
			for (TObjectIterator<UFGPowerCircuit> It; It; ++It)
			{
				UFGPowerCircuit* C = *It;
				if (!IsValid(C) || C->HasAnyFlags(RF_ClassDefaultObject) || C->GetWorld() != World)
				{
					continue;
				}
				if (C->GetComponents().Num() < (int32)MinConnections)
				{
					continue;
				}
				Circuits.Add(C);
			}
			Circuits.Sort([](const UFGPowerCircuit& A, const UFGPowerCircuit& B)
			{
				FPowerCircuitStats SA, SB;
				A.GetStats(SA);
				B.GetStats(SB);
				return SA.PowerProductionCapacity > SB.PowerProductionCapacity;
			});
			TArray<TSharedPtr<FJsonValue>> CircuitList;
			for (UFGPowerCircuit* C : Circuits)
			{
				CircuitList.Add(MakeShared<FJsonValueObject>(CircuitJson(C)));
			}
			TArray<TSharedPtr<FJsonValue>> Switches;
			for (TActorIterator<AFGBuildableCircuitSwitch> It(World); It; ++It)
			{
				if (IsValid(*It))
				{
					Switches.Add(MakeShared<FJsonValueObject>(SwitchJson(*It)));
				}
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetArrayField(TEXT("circuits"), CircuitList);
			Out->SetArrayField(TEXT("switches"), Switches);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolSetPower(const TSharedPtr<FJsonObject>& Args)
	{
		double ResetFuseId = -1;
		const bool bReset = McpGame::ReadNumber(Args, TEXT("reset_fuse"), ResetFuseId);
		FString SwitchPath;
		Args->TryGetStringField(TEXT("switch"), SwitchPath);
		FVector At = FVector::ZeroVector;
		const bool bAt = McpGame::ReadPoint(Args, TEXT(""), At);
		double Radius = 10;
		McpGame::ReadNumber(Args, TEXT("radius_m"), Radius);
		bool bOn = false;
		const bool bHasOn = Args->TryGetBoolField(TEXT("on"), bOn);
		double Priority = 0;
		const bool bHasPriority = McpGame::ReadNumber(Args, TEXT("priority"), Priority);
		FString Name;
		const bool bHasName = Args->TryGetStringField(TEXT("name"), Name);
		const bool bSwitchChange = bHasOn || bHasPriority || bHasName;
		if (!bReset && !bSwitchChange)
		{
			return McpGame::Error(TEXT("nothing to do: give reset_fuse, or a switch (switch path or x,y,z) with on, priority or name"));
		}
		if (bSwitchChange && SwitchPath.IsEmpty() && !bAt)
		{
			return McpGame::Error(TEXT("which switch: switch (a path from power_grids) or x, y, z (meters)"));
		}
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([=, &Result]()
		{
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			if (bReset)
			{
				UFGPowerCircuit* Found = nullptr;
				for (TObjectIterator<UFGPowerCircuit> It; It; ++It)
				{
					if (IsValid(*It) && It->GetWorld() == World && It->GetCircuitID() == (int32)ResetFuseId)
					{
						Found = *It;
						break;
					}
				}
				if (!Found)
				{
					Result = McpGame::Error(FString::Printf(TEXT("no power circuit %d"), (int32)ResetFuseId));
					return;
				}
				const bool bWasTriggered = Found->IsFuseTriggered();
				Found->ResetFuse();
				TSharedRef<FJsonObject> R = CircuitJson(Found);
				R->SetBoolField(TEXT("fuseWasTriggered"), bWasTriggered);
				Out->SetObjectField(TEXT("circuit"), R);
			}
			if (bSwitchChange)
			{
				AFGBuildableCircuitSwitch* S = nullptr;
				if (!SwitchPath.IsEmpty())
				{
					S = FindObject<AFGBuildableCircuitSwitch>(nullptr, *SwitchPath);
				}
				else
				{
					double Best = McpGame::ToCm(Radius) * McpGame::ToCm(Radius);
					for (TActorIterator<AFGBuildableCircuitSwitch> It(World); It; ++It)
					{
						const double D = FVector::DistSquared(It->GetActorLocation(), At);
						if (IsValid(*It) && D <= Best)
						{
							Best = D;
							S = *It;
						}
					}
				}
				if (!IsValid(S))
				{
					Result = McpGame::Error(TEXT("no power switch found there"));
					return;
				}
				const TSharedRef<FJsonObject> Before = SwitchJson(S);
				if (bHasName)
				{
					IFGBuildingTagInterface::Execute_SetHasBuildingTag(S, !Name.IsEmpty());
					IFGBuildingTagInterface::Execute_SetBuildingTag(S, Name);
				}
				if (bHasPriority)
				{
					AFGBuildablePriorityPowerSwitch* P = Cast<AFGBuildablePriorityPowerSwitch>(S);
					if (!P)
					{
						Result = McpGame::Error(TEXT("priority is only for priority power switches"));
						return;
					}
					P->SetPriority((int32)Priority);
				}
				if (bHasOn)
				{
					S->SetSwitchOn(bOn);
				}
				TSharedRef<FJsonObject> Sw = MakeShared<FJsonObject>();
				Sw->SetObjectField(TEXT("before"), Before);
				Sw->SetObjectField(TEXT("after"), SwitchJson(S));
				Out->SetObjectField(TEXT("switch"), Sw);
			}
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolRegistrar RegisterPowerGrids({
		TEXT("power_grids"),
		LR"json({"name":"power_grids","description":"Every power circuit, largest capacity first: id, groupId, connections, hasPower, fuseTriggered, capacityMW, producedMW, consumedMW, maxConsumptionMW, boostProducedMW, batteries (storedMWh, capacityMWh, inMW, outMW, secondsToEmpty, secondsToFull). Also every power switch: object, class, at, on, name, the circuits on each side (circuitA, circuitB), priority for priority switches. Args: min_connections (default 2: leave out circuits with fewer connections, such as a lone pole).","inputSchema":{"type":"object","properties":{"min_connections":{"type":"integer"}}}})json",
		&ToolPowerGrids});

	FMcpToolRegistrar RegisterSetPower({
		TEXT("set_power"),
		LR"json({"name":"set_power","description":"Change power: reset_fuse (a circuit id from power_grids) restores a blown fuse; a switch, given by switch (object path from power_grids) or the nearest to x,y,z within radius_m (default 10), takes on (true/false), priority (priority switches) and name. Returns the circuit and the switch before and after.","inputSchema":{"type":"object","properties":{"reset_fuse":{"type":"integer"},"switch":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"on":{"type":"boolean"},"priority":{"type":"integer"},"name":{"type":"string"}}}})json",
		&ToolSetPower});
}
