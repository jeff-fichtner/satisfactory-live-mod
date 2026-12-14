// Signs: read and set everything the game's sign editor sets (layout, text and icon elements,
// colours, emissive, glossiness) on placed widget signs.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Buildables/FGBuildableWidgetSign.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGSignTypes.h"

namespace
{
	TArray<FString> AvailableLayouts(AFGBuildableWidgetSign* Sign, const FPrefabSignData& Data)
	{
		TSubclassOf<UFGSignTypeDescriptor> Desc = Data.SignTypeDesc;
		if (!Desc)
		{
			Desc = Sign->GetSignTypeDescriptor_Implementation();
		}
		TArray<FString> Paths;
		if (const UFGSignTypeDescriptor* Cdo = Desc ? Desc->GetDefaultObject<UFGSignTypeDescriptor>() : nullptr)
		{
			for (const TSoftClassPtr<UFGSignPrefabWidget>& Layout : Cdo->GetPrefabArray())
			{
				Paths.Add(Layout.ToSoftObjectPath().ToString());
			}
		}
		return Paths;
	}

	TSharedRef<FJsonObject> DescribeSign(AFGBuildableWidgetSign* Sign)
	{
		FPrefabSignData Data;
		Sign->GetSignPrefabData(Data);
		TMap<FString, FString> DefaultTexts;
		TMap<FString, int32> DefaultIcons;
		Sign->GetDefaultSignMaps(DefaultTexts, DefaultIcons);

		const TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetStringField(TEXT("class"), Sign->GetClass()->GetName());
		Obj->SetObjectField(TEXT("at"), McpGame::PointToJson(Sign->GetActorLocation()));
		Obj->SetNumberField(TEXT("yaw"), Sign->GetActorRotation().Yaw);
		Obj->SetStringField(TEXT("layout"), Data.PrefabLayout.ToSoftObjectPath().ToString());
		Obj->SetStringField(TEXT("signType"), Data.SignTypeDesc ? Data.SignTypeDesc->GetName() : FString());

		TArray<TSharedPtr<FJsonValue>> Layouts;
		for (const FString& Path : AvailableLayouts(Sign, Data))
		{
			Layouts.Add(MakeShared<FJsonValueString>(Path));
		}
		Obj->SetArrayField(TEXT("availableLayouts"), Layouts);

		const TSharedRef<FJsonObject> Texts = MakeShared<FJsonObject>();
		for (const TPair<FString, FString>& Pair : Data.TextElementData)
		{
			Texts->SetStringField(Pair.Key, Pair.Value);
		}
		Obj->SetObjectField(TEXT("texts"), Texts);

		const TSharedRef<FJsonObject> Icons = MakeShared<FJsonObject>();
		for (const TPair<FString, int32>& Pair : Data.IconElementData)
		{
			Icons->SetNumberField(Pair.Key, Pair.Value);
		}
		Obj->SetObjectField(TEXT("icons"), Icons);

		TArray<TSharedPtr<FJsonValue>> TextElements;
		for (const TPair<FString, FString>& Pair : DefaultTexts)
		{
			TextElements.Add(MakeShared<FJsonValueString>(Pair.Key));
		}
		Obj->SetArrayField(TEXT("layoutTextElements"), TextElements);

		TArray<TSharedPtr<FJsonValue>> IconElements;
		for (const TPair<FString, int32>& Pair : DefaultIcons)
		{
			IconElements.Add(MakeShared<FJsonValueString>(Pair.Key));
		}
		Obj->SetArrayField(TEXT("layoutIconElements"), IconElements);

		Obj->SetObjectField(TEXT("foreground"), McpGame::ColorToJson(Data.ForegroundColor));
		Obj->SetObjectField(TEXT("background"), McpGame::ColorToJson(Data.BackgroundColor));
		Obj->SetObjectField(TEXT("auxiliary"), McpGame::ColorToJson(Data.AuxiliaryColor));
		Obj->SetNumberField(TEXT("emissive"), Data.Emissive);
		Obj->SetNumberField(TEXT("glossiness"), Data.Glossiness);
		return Obj;
	}

	AFGBuildableWidgetSign* NearestSign(UWorld* World, const FVector& Center, double RadiusCm)
	{
		AFGBuildableWidgetSign* Best = nullptr;
		double BestDistSq = RadiusCm * RadiusCm;
		for (TActorIterator<AFGBuildableWidgetSign> It(World); It; ++It)
		{
			AFGBuildableWidgetSign* Sign = *It;
			if (!IsValid(Sign))
			{
				continue;
			}
			const double DistSq = FVector::DistSquared(Sign->GetActorLocation(), Center);
			if (DistSq <= BestDistSq)
			{
				BestDistSq = DistSq;
				Best = Sign;
			}
		}
		return Best;
	}

	FMcpToolResult ToolGetSigns(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FVector Center;
		const bool bNear = McpGame::ReadPoint(Args, TEXT("near_"), Center);
		double RadiusM = 30;
		McpGame::ReadNumber(Args, TEXT("radius_m"), RadiusM);
		double Limit = 20;
		McpGame::ReadNumber(Args, TEXT("limit"), Limit);

		TArray<TSharedPtr<FJsonValue>> Signs;
		int32 Total = 0;
		const bool bRan = McpGame::RunOnGameThread([World, bNear, Center, RadiusM, Limit, &Signs, &Total]()
		{
			for (TActorIterator<AFGBuildableWidgetSign> It(World); It; ++It)
			{
				AFGBuildableWidgetSign* Sign = *It;
				if (!IsValid(Sign))
				{
					continue;
				}
				if (bNear && FVector::Dist(Sign->GetActorLocation(), Center) > McpGame::ToCm(RadiusM))
				{
					continue;
				}
				++Total;
				if (Signs.Num() < static_cast<int32>(Limit))
				{
					Signs.Add(MakeShared<FJsonValueObject>(DescribeSign(Sign)));
				}
			}
		});
		if (!bRan)
		{
			return McpGame::Error(TEXT("game thread timeout"));
		}
		const TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetNumberField(TEXT("total"), Total);
		Out->SetArrayField(TEXT("signs"), Signs);
		return McpGame::Ok(Out);
	}

	FMcpToolResult ToolSetSign(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FVector Center;
		if (!McpGame::ReadPoint(Args, TEXT(""), Center))
		{
			return McpGame::Error(TEXT("arguments x,y,z (meters) required"));
		}
		double RadiusM = 5;
		McpGame::ReadNumber(Args, TEXT("radius_m"), RadiusM);

		// Parsed before the game thread so a malformed argument changes nothing.
		FLinearColor Colors[3];
		bool bHasColor[3] = {false, false, false};
		const TCHAR* ColorFields[3] = {TEXT("foreground"), TEXT("background"), TEXT("auxiliary")};
		for (int32 I = 0; I < 3; ++I)
		{
			if (Args->HasField(ColorFields[I]))
			{
				FString ColorError;
				if (!McpGame::ColorFromJson(Args->TryGetField(ColorFields[I]), Colors[I], ColorError))
				{
					return McpGame::Error(FString::Printf(TEXT("%s: %s"), ColorFields[I], *ColorError));
				}
				bHasColor[I] = true;
			}
		}
		TMap<FString, FString> NewTexts;
		const TSharedPtr<FJsonObject>* TextsObj = nullptr;
		if (Args->TryGetObjectField(TEXT("texts"), TextsObj) && TextsObj)
		{
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : (*TextsObj)->Values)
			{
				NewTexts.Add(Pair.Key, Pair.Value.IsValid() ? Pair.Value->AsString() : FString());
			}
		}
		TMap<FString, int32> NewIcons;
		const TSharedPtr<FJsonObject>* IconsObj = nullptr;
		if (Args->TryGetObjectField(TEXT("icons"), IconsObj) && IconsObj)
		{
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : (*IconsObj)->Values)
			{
				if (!Pair.Value.IsValid() || Pair.Value->Type != EJson::Number)
				{
					return McpGame::Error(FString::Printf(TEXT("icons.%s must be an icon id (number)"), *Pair.Key));
				}
				NewIcons.Add(Pair.Key, static_cast<int32>(Pair.Value->AsNumber()));
			}
		}
		bool bReplaceTexts = false;
		Args->TryGetBoolField(TEXT("replace_texts"), bReplaceTexts);
		bool bReplaceIcons = false;
		Args->TryGetBoolField(TEXT("replace_icons"), bReplaceIcons);
		FString Layout;
		Args->TryGetStringField(TEXT("layout"), Layout);
		double Emissive = 0, Glossiness = 0;
		const bool bEmissive = McpGame::ReadNumber(Args, TEXT("emissive"), Emissive);
		const bool bGlossiness = McpGame::ReadNumber(Args, TEXT("glossiness"), Glossiness);

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([&]()
		{
			AFGBuildableWidgetSign* Sign = NearestSign(World, Center, McpGame::ToCm(RadiusM));
			if (!Sign)
			{
				Result = McpGame::Error(FString::Printf(TEXT("no sign within %.1f m"), RadiusM));
				return;
			}
			FPrefabSignData Data;
			Sign->GetSignPrefabData(Data);

			if (!Layout.IsEmpty())
			{
				// A full path, or a part of one of the sign type's layout paths.
				const TArray<FString> Available = AvailableLayouts(Sign, Data);
				FString Chosen;
				for (const FString& Path : Available)
				{
					if (Path.Equals(Layout, ESearchCase::IgnoreCase))
					{
						Chosen = Path;
						break;
					}
				}
				if (Chosen.IsEmpty())
				{
					for (const FString& Path : Available)
					{
						if (Path.Contains(Layout, ESearchCase::IgnoreCase))
						{
							Chosen = Path;
							break;
						}
					}
				}
				if (Chosen.IsEmpty())
				{
					Chosen = Layout;
				}
				const TSoftClassPtr<UFGSignPrefabWidget> LayoutClass{FSoftObjectPath(Chosen)};
				if (!LayoutClass.LoadSynchronous())
				{
					Result = McpGame::Error(FString::Printf(TEXT("no layout \"%s\"; this sign's layouts: %s"), *Layout, *FString::Join(Available, TEXT(", "))));
					return;
				}
				Data.PrefabLayout = LayoutClass;
			}

			if (bReplaceTexts)
			{
				Data.TextElementData.Reset();
			}
			Data.TextElementData.Append(NewTexts);
			if (bReplaceIcons)
			{
				Data.IconElementData.Reset();
			}
			Data.IconElementData.Append(NewIcons);
			if (bHasColor[0]) Data.ForegroundColor = Colors[0];
			if (bHasColor[1]) Data.BackgroundColor = Colors[1];
			if (bHasColor[2]) Data.AuxiliaryColor = Colors[2];
			if (bEmissive) Data.Emissive = static_cast<float>(Emissive);
			if (bGlossiness) Data.Glossiness = static_cast<float>(Glossiness);

			Sign->SetPrefabSignData(Data);

			const TSharedRef<FJsonObject> Out = DescribeSign(Sign);
			TMap<FString, FString> DefaultTexts;
			TMap<FString, int32> DefaultIcons;
			Sign->GetDefaultSignMaps(DefaultTexts, DefaultIcons);
			TArray<TSharedPtr<FJsonValue>> NotInLayout;
			for (const TPair<FString, FString>& Pair : NewTexts)
			{
				if (!DefaultTexts.Contains(Pair.Key))
				{
					NotInLayout.Add(MakeShared<FJsonValueString>(Pair.Key));
				}
			}
			for (const TPair<FString, int32>& Pair : NewIcons)
			{
				if (!DefaultIcons.Contains(Pair.Key))
				{
					NotInLayout.Add(MakeShared<FJsonValueString>(Pair.Key));
				}
			}
			if (NotInLayout.Num() > 0)
			{
				Out->SetArrayField(TEXT("setButNotInLayout"), NotInLayout);
			}
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolRegistrar RegisterGetSigns({
		TEXT("get_signs"),
		LR"json({"name":"get_signs","description":"Read placed signs (widget signs): position, layout and the sign type's available layouts, text and icon element values, the layout's element names, foreground/background/auxiliary colours, emissive, glossiness. Args: near_x,near_y,near_z + radius_m (default 30) to filter, limit (default 20).","inputSchema":{"type":"object","properties":{"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"limit":{"type":"integer"}}}})json",
		&ToolGetSigns});

	FMcpToolRegistrar RegisterSetSign({
		TEXT("set_sign"),
		LR"json({"name":"set_sign","description":"Set anything on the nearest sign to x,y,z (within radius_m, default 5), as the in-game sign editor does. Fields left out keep their value. texts: {elementName: text} (merged; replace_texts clears the others first); icons: {elementName: iconId} (replace_icons likewise); layout: a layout path or part of one (see get_signs availableLayouts); foreground/background/auxiliary: \"#RRGGBB[AA]\" (sRGB) or [r,g,b(,a)] (linear 0-1); emissive; glossiness. Returns the sign as get_signs describes it.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"texts":{"type":"object","additionalProperties":{"type":"string"}},"replace_texts":{"type":"boolean"},"icons":{"type":"object","additionalProperties":{"type":"integer"}},"replace_icons":{"type":"boolean"},"layout":{"type":"string"},"foreground":{},"background":{},"auxiliary":{},"emissive":{"type":"number"},"glossiness":{"type":"number"}},"required":["x","y","z"]}})json",
		&ToolSetSign});
}
