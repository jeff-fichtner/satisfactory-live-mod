// Any game object, through Unreal's reflection: find objects, read every property, set any
// property and call any reflected function by name. Values are Unreal's text format (the
// form the editor copies and pastes). This reaches everything the dedicated tools don't
// cover yet; a wrong value or call can break the game, as it could for a mod.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Components/ActorComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/WorldSettings.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectIterator.h"

namespace
{
	FString ExportValue(const FProperty* Prop, const void* Container, UObject* Owner, int32 MaxChars)
	{
		FString Text;
		for (int32 Index = 0; Index < Prop->ArrayDim; ++Index)
		{
			FString Element;
			Prop->ExportTextItem_Direct(Element, Prop->ContainerPtrToValuePtr<void>(Container, Index), nullptr, Owner, PPF_None);
			Text += (Index > 0 ? TEXT(", ") : TEXT("")) + Element;
		}
		if (Prop->ArrayDim > 1)
		{
			Text = TEXT("[") + Text + TEXT("]");
		}
		if (MaxChars > 0 && Text.Len() > MaxChars)
		{
			Text = Text.Left(MaxChars) + FString::Printf(TEXT("... (%d chars)"), Text.Len());
		}
		return Text;
	}

	/**
	 * The object an argument set names: object (a path from an earlier reply); or target
	 * (player, controller, gamestate, gamemode, worldsettings); or class (a class-name part:
	 * the nearest actor to near_x/y/z, or the first found). component then picks one of the
	 * actor's components by name or class part.
	 */
	UObject* ResolveObject(UWorld* World, const TSharedPtr<FJsonObject>& Args, FString& OutError)
	{
		UObject* Found = nullptr;
		FString Path, Target, ClassPart, ComponentPart;
		Args->TryGetStringField(TEXT("object"), Path);
		Args->TryGetStringField(TEXT("target"), Target);
		Args->TryGetStringField(TEXT("class"), ClassPart);
		Args->TryGetStringField(TEXT("component"), ComponentPart);

		if (!Path.IsEmpty())
		{
			Found = FindObject<UObject>(nullptr, *Path);
			if (!Found)
			{
				OutError = FString::Printf(TEXT("no object at path %s"), *Path);
				return nullptr;
			}
		}
		else if (!Target.IsEmpty())
		{
			APlayerController* Pc = World->GetFirstPlayerController();
			if (Target.Equals(TEXT("player"), ESearchCase::IgnoreCase)) Found = Pc ? Pc->GetPawn() : nullptr;
			else if (Target.Equals(TEXT("controller"), ESearchCase::IgnoreCase)) Found = Pc;
			else if (Target.Equals(TEXT("gamestate"), ESearchCase::IgnoreCase)) Found = World->GetGameState();
			else if (Target.Equals(TEXT("gamemode"), ESearchCase::IgnoreCase)) Found = World->GetAuthGameMode();
			else if (Target.Equals(TEXT("worldsettings"), ESearchCase::IgnoreCase)) Found = World->GetWorldSettings();
			else
			{
				OutError = FString::Printf(TEXT("target \"%s\" is not player, controller, gamestate, gamemode or worldsettings"), *Target);
				return nullptr;
			}
			if (!Found)
			{
				OutError = FString::Printf(TEXT("there is no %s right now"), *Target);
				return nullptr;
			}
		}
		else if (!ClassPart.IsEmpty())
		{
			FVector Near;
			const bool bNear = McpGame::ReadPoint(Args, TEXT("near_"), Near);
			double RadiusM = 1e9;
			McpGame::ReadNumber(Args, TEXT("radius_m"), RadiusM);
			double BestDistSq = TNumericLimits<double>::Max();
			for (TActorIterator<AActor> It(World); It; ++It)
			{
				AActor* Actor = *It;
				if (!IsValid(Actor) || !Actor->GetClass()->GetName().Contains(ClassPart, ESearchCase::IgnoreCase))
				{
					continue;
				}
				const double DistSq = bNear ? FVector::DistSquared(Actor->GetActorLocation(), Near) : 0.0;
				if (bNear && DistSq > FMath::Square(McpGame::ToCm(RadiusM)))
				{
					continue;
				}
				if (DistSq < BestDistSq)
				{
					BestDistSq = DistSq;
					Found = Actor;
					if (!bNear)
					{
						break;
					}
				}
			}
			if (!Found)
			{
				OutError = FString::Printf(TEXT("no actor whose class contains \"%s\"%s"), *ClassPart, bNear ? TEXT(" in range") : TEXT(""));
				return nullptr;
			}
		}
		else
		{
			OutError = TEXT("name the object: object (path), target, or class (+ near_x/y/z)");
			return nullptr;
		}

		if (!ComponentPart.IsEmpty())
		{
			AActor* Actor = Cast<AActor>(Found);
			if (!Actor)
			{
				OutError = TEXT("component needs an actor");
				return nullptr;
			}
			for (UActorComponent* Component : Actor->GetComponents())
			{
				if (Component && (Component->GetName().Contains(ComponentPart, ESearchCase::IgnoreCase) || Component->GetClass()->GetName().Contains(ComponentPart, ESearchCase::IgnoreCase)))
				{
					return Component;
				}
			}
			OutError = FString::Printf(TEXT("%s has no component matching \"%s\""), *Actor->GetName(), *ComponentPart);
			return nullptr;
		}
		return Found;
	}

	TSharedRef<FJsonObject> Identify(UObject* Obj)
	{
		const TSharedRef<FJsonObject> Id = MakeShared<FJsonObject>();
		Id->SetStringField(TEXT("object"), Obj->GetPathName());
		Id->SetStringField(TEXT("class"), Obj->GetClass()->GetName());
		if (const AActor* Actor = Cast<AActor>(Obj))
		{
			Id->SetObjectField(TEXT("at"), McpGame::PointToJson(Actor->GetActorLocation()));
		}
		return Id;
	}

	/** A property by name, or a dotted path into struct members ("mTransform.Translation"). */
	bool FindPropertyPath(UObject* Obj, const FString& Name, FProperty*& OutProp, void*& OutContainer, FString& OutError)
	{
		TArray<FString> Parts;
		Name.ParseIntoArray(Parts, TEXT("."));
		UStruct* Struct = Obj->GetClass();
		void* Container = Obj;
		for (int32 I = 0; I < Parts.Num(); ++I)
		{
			FProperty* Prop = FindFProperty<FProperty>(Struct, FName(*Parts[I]));
			if (!Prop)
			{
				OutError = FString::Printf(TEXT("%s has no property %s"), *Struct->GetName(), *Parts[I]);
				return false;
			}
			if (I == Parts.Num() - 1)
			{
				OutProp = Prop;
				OutContainer = Container;
				return true;
			}
			const FStructProperty* StructProp = CastField<FStructProperty>(Prop);
			if (!StructProp)
			{
				OutError = FString::Printf(TEXT("%s is not a struct, so it has no members"), *Parts[I]);
				return false;
			}
			Container = StructProp->ContainerPtrToValuePtr<void>(Container);
			Struct = StructProp->Struct;
		}
		OutError = TEXT("property name missing");
		return false;
	}

	FMcpToolResult ToolFindObjects(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FString ClassPart;
		if (!Args->TryGetStringField(TEXT("class"), ClassPart) || ClassPart.IsEmpty())
		{
			return McpGame::Error(TEXT("class (a part of the class name) required"));
		}
		FVector Near;
		const bool bNear = McpGame::ReadPoint(Args, TEXT("near_"), Near);
		double RadiusM = 100;
		McpGame::ReadNumber(Args, TEXT("radius_m"), RadiusM);
		double Limit = 20;
		McpGame::ReadNumber(Args, TEXT("limit"), Limit);
		bool bAllObjects = false;
		Args->TryGetBoolField(TEXT("include_non_actors"), bAllObjects);

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([&]()
		{
			TArray<TSharedPtr<FJsonValue>> Items;
			int32 Total = 0;
			for (TActorIterator<AActor> It(World); It; ++It)
			{
				AActor* Actor = *It;
				if (!IsValid(Actor) || !Actor->GetClass()->GetName().Contains(ClassPart, ESearchCase::IgnoreCase))
				{
					continue;
				}
				if (bNear && FVector::Dist(Actor->GetActorLocation(), Near) > McpGame::ToCm(RadiusM))
				{
					continue;
				}
				++Total;
				if (Items.Num() < static_cast<int32>(Limit))
				{
					Items.Add(MakeShared<FJsonValueObject>(Identify(Actor)));
				}
			}
			if (bAllObjects)
			{
				for (TObjectIterator<UObject> It; It; ++It)
				{
					UObject* Obj = *It;
					if (!IsValid(Obj) || Obj->IsA<AActor>() || Obj->GetWorld() != World || !Obj->GetClass()->GetName().Contains(ClassPart, ESearchCase::IgnoreCase))
					{
						continue;
					}
					++Total;
					if (Items.Num() < static_cast<int32>(Limit))
					{
						Items.Add(MakeShared<FJsonValueObject>(Identify(Obj)));
					}
				}
			}
			const TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetNumberField(TEXT("total"), Total);
			Out->SetArrayField(TEXT("objects"), Items);
			Result = McpGame::Ok(Out);
		}, 30.f);
		return Result;
	}

	FMcpToolResult ToolDescribeObject(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FString Filter;
		Args->TryGetStringField(TEXT("filter"), Filter);
		bool bFunctions = false;
		Args->TryGetBoolField(TEXT("functions"), bFunctions);
		bool bComponents = false;
		Args->TryGetBoolField(TEXT("components"), bComponents);
		double MaxChars = 300;
		McpGame::ReadNumber(Args, TEXT("max_value_chars"), MaxChars);

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([&]()
		{
			FString Error;
			UObject* Obj = ResolveObject(World, Args, Error);
			if (!Obj)
			{
				Result = McpGame::Error(Error);
				return;
			}
			const TSharedRef<FJsonObject> Out = Identify(Obj);
			TArray<TSharedPtr<FJsonValue>> Props;
			for (TFieldIterator<FProperty> It(Obj->GetClass()); It; ++It)
			{
				const FProperty* Prop = *It;
				if (!Filter.IsEmpty() && !Prop->GetName().Contains(Filter, ESearchCase::IgnoreCase))
				{
					continue;
				}
				const TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
				P->SetStringField(TEXT("name"), Prop->GetName());
				P->SetStringField(TEXT("type"), Prop->GetCPPType());
				P->SetStringField(TEXT("value"), ExportValue(Prop, Obj, Obj, static_cast<int32>(MaxChars)));
				P->SetStringField(TEXT("declaredIn"), Prop->GetOwnerStruct() ? Prop->GetOwnerStruct()->GetName() : FString());
				Props.Add(MakeShared<FJsonValueObject>(P));
			}
			Out->SetArrayField(TEXT("properties"), Props);

			if (bFunctions)
			{
				TArray<TSharedPtr<FJsonValue>> Functions;
				for (TFieldIterator<UFunction> It(Obj->GetClass()); It; ++It)
				{
					const UFunction* Fn = *It;
					if (!Filter.IsEmpty() && !Fn->GetName().Contains(Filter, ESearchCase::IgnoreCase))
					{
						continue;
					}
					TArray<FString> Params;
					FString Returns;
					for (TFieldIterator<FProperty> P(Fn); P && P->HasAnyPropertyFlags(CPF_Parm); ++P)
					{
						if (P->HasAnyPropertyFlags(CPF_ReturnParm))
						{
							Returns = P->GetCPPType();
							continue;
						}
						const bool bOut = P->HasAnyPropertyFlags(CPF_OutParm) && !P->HasAnyPropertyFlags(CPF_ReferenceParm | CPF_ConstParm);
						Params.Add(FString::Printf(TEXT("%s%s %s"), bOut ? TEXT("out ") : TEXT(""), *P->GetCPPType(), *P->GetName()));
					}
					Functions.Add(MakeShared<FJsonValueString>(FString::Printf(TEXT("%s %s(%s)"), Returns.IsEmpty() ? TEXT("void") : *Returns, *Fn->GetName(), *FString::Join(Params, TEXT(", ")))));
				}
				Out->SetArrayField(TEXT("functions"), Functions);
			}

			if (bComponents)
			{
				if (const AActor* Actor = Cast<AActor>(Obj))
				{
					TArray<TSharedPtr<FJsonValue>> Components;
					for (UActorComponent* Component : Actor->GetComponents())
					{
						if (Component)
						{
							Components.Add(MakeShared<FJsonValueString>(FString::Printf(TEXT("%s (%s)"), *Component->GetName(), *Component->GetClass()->GetName())));
						}
					}
					Out->SetArrayField(TEXT("components"), Components);
				}
			}
			Result = McpGame::Ok(Out);
		}, 30.f);
		return Result;
	}

	FMcpToolResult ToolSetProperty(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FString Name, Value;
		if (!Args->TryGetStringField(TEXT("property"), Name) || !Args->TryGetStringField(TEXT("value"), Value))
		{
			return McpGame::Error(TEXT("property and value (Unreal text format) required"));
		}

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([&]()
		{
			FString Error;
			UObject* Obj = ResolveObject(World, Args, Error);
			if (!Obj)
			{
				Result = McpGame::Error(Error);
				return;
			}
			FProperty* Prop = nullptr;
			void* Container = nullptr;
			if (!FindPropertyPath(Obj, Name, Prop, Container, Error))
			{
				Result = McpGame::Error(Error);
				return;
			}
			const FString Before = ExportValue(Prop, Container, Obj, 0);
			FStringOutputDevice ImportErrors;
			if (!Prop->ImportText_InContainer(*Value, Container, Obj, PPF_None, &ImportErrors))
			{
				Result = McpGame::Error(FString::Printf(TEXT("could not read \"%s\" as %s: %s"), *Value, *Prop->GetCPPType(), *ImportErrors));
				return;
			}
			const TSharedRef<FJsonObject> Out = Identify(Obj);
			Out->SetStringField(TEXT("property"), Name);
			Out->SetStringField(TEXT("type"), Prop->GetCPPType());
			Out->SetStringField(TEXT("before"), Before);
			Out->SetStringField(TEXT("after"), ExportValue(Prop, Container, Obj, 0));
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolCallFunction(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FString FunctionName;
		if (!Args->TryGetStringField(TEXT("function"), FunctionName))
		{
			return McpGame::Error(TEXT("function required"));
		}
		TMap<FString, FString> ArgTexts;
		const TSharedPtr<FJsonObject>* ArgsObj = nullptr;
		if (Args->TryGetObjectField(TEXT("args"), ArgsObj) && ArgsObj)
		{
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : (*ArgsObj)->Values)
			{
				FString Text;
				if (Pair.Value.IsValid() && Pair.Value->TryGetString(Text))
				{
					ArgTexts.Add(Pair.Key, Text);
				}
				else if (Pair.Value.IsValid() && Pair.Value->Type == EJson::Number)
				{
					ArgTexts.Add(Pair.Key, FString::SanitizeFloat(Pair.Value->AsNumber()));
				}
				else if (Pair.Value.IsValid() && Pair.Value->Type == EJson::Boolean)
				{
					ArgTexts.Add(Pair.Key, Pair.Value->AsBool() ? TEXT("True") : TEXT("False"));
				}
				else
				{
					return McpGame::Error(FString::Printf(TEXT("args.%s must be a string (Unreal text format), number or boolean"), *Pair.Key));
				}
			}
		}

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([&]()
		{
			FString Error;
			UObject* Obj = ResolveObject(World, Args, Error);
			if (!Obj)
			{
				Result = McpGame::Error(Error);
				return;
			}
			UFunction* Fn = Obj->FindFunction(FName(*FunctionName));
			if (!Fn)
			{
				Result = McpGame::Error(FString::Printf(TEXT("%s has no function %s (describe_object with functions:true lists them)"), *Obj->GetClass()->GetName(), *FunctionName));
				return;
			}

			TArray<uint8> Buffer;
			Buffer.SetNumZeroed(FMath::Max<int32>(Fn->ParmsSize, 1));
			uint8* Params = Buffer.GetData();
			TArray<FString> Missing;
			for (TFieldIterator<FProperty> It(Fn); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
			{
				It->InitializeValue_InContainer(Params);
			}
			bool bArgError = false;
			for (TFieldIterator<FProperty> It(Fn); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
			{
				FProperty* P = *It;
				if (P->HasAnyPropertyFlags(CPF_ReturnParm))
				{
					continue;
				}
				const bool bPureOut = P->HasAnyPropertyFlags(CPF_OutParm) && !P->HasAnyPropertyFlags(CPF_ReferenceParm | CPF_ConstParm);
				const FString* Text = ArgTexts.Find(P->GetName());
				if (!Text)
				{
					if (!bPureOut)
					{
						Missing.Add(P->GetName());
					}
					continue;
				}
				FStringOutputDevice ImportErrors;
				if (!P->ImportText_InContainer(**Text, Params, Obj, PPF_None, &ImportErrors))
				{
					Error = FString::Printf(TEXT("could not read args.%s \"%s\" as %s: %s"), *P->GetName(), **Text, *P->GetCPPType(), *ImportErrors);
					bArgError = true;
					break;
				}
			}
			if (!bArgError)
			{
				Obj->ProcessEvent(Fn, Params);
			}

			const TSharedRef<FJsonObject> Out = Identify(Obj);
			Out->SetStringField(TEXT("function"), Fn->GetName());
			if (!bArgError)
			{
				const TSharedRef<FJsonObject> Outputs = MakeShared<FJsonObject>();
				for (TFieldIterator<FProperty> It(Fn); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
				{
					if (It->HasAnyPropertyFlags(CPF_ReturnParm | CPF_OutParm))
					{
						Outputs->SetStringField(It->HasAnyPropertyFlags(CPF_ReturnParm) ? TEXT("return") : It->GetName(), ExportValue(*It, Params, Obj, 0));
					}
				}
				Out->SetObjectField(TEXT("outputs"), Outputs);
				if (Missing.Num() > 0)
				{
					TArray<TSharedPtr<FJsonValue>> MissingJson;
					for (const FString& M : Missing)
					{
						MissingJson.Add(MakeShared<FJsonValueString>(M));
					}
					Out->SetArrayField(TEXT("argsLeftAtDefault"), MissingJson);
				}
			}
			for (TFieldIterator<FProperty> It(Fn); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
			{
				It->DestroyValue_InContainer(Params);
			}
			Result = bArgError ? McpGame::Error(Error) : McpGame::Ok(Out);
		}, 30.f);
		return Result;
	}

	const TCHAR* TargetSchema = LR"json("object":{"type":"string"},"target":{"type":"string","enum":["player","controller","gamestate","gamemode","worldsettings"]},"class":{"type":"string"},"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"component":{"type":"string"})json";

	FString Schema(const TCHAR* Name, const TCHAR* Description, const TCHAR* ExtraProperties, const TCHAR* Required)
	{
		return FString::Printf(TEXT("{\"name\":\"%s\",\"description\":\"%s\",\"inputSchema\":{\"type\":\"object\",\"properties\":{%s%s}%s}}"),
			Name, Description, TargetSchema, ExtraProperties, Required);
	}

	const TCHAR* TargetHelp = TEXT("Name the object by object (a path from an earlier reply), target (player, controller, gamestate, gamemode, worldsettings), or class (part of a class name: the nearest actor to near_x/y/z within radius_m, else the first found); component then picks one of its components by name or class part.");

	FMcpToolRegistrar RegisterFindObjects({
		TEXT("find_objects"),
		LR"json({"name":"find_objects","description":"Find game objects by part of their class name (any actor: buildings, subsystems such as FGSchematicManager, FGResearchManager, FGResourceSinkSubsystem, vehicles, creatures). Returns each object's path, class and position. Args: class (required), near_x/y/z + radius_m (default 100), limit (default 20), include_non_actors (also search components and other objects in the world; slower).","inputSchema":{"type":"object","properties":{"class":{"type":"string"},"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"limit":{"type":"integer"},"include_non_actors":{"type":"boolean"}},"required":["class"]}})json",
		&ToolFindObjects});

	FMcpToolRegistrar RegisterDescribeObject({
		TEXT("describe_object"),
		Schema(TEXT("describe_object"),
			*FString::Printf(TEXT("Every property of a game object with its type and current value (Unreal text format), and optionally its functions and components. %s Args: filter (part of a property or function name), functions (bool), components (bool), max_value_chars (default 300, 0 = whole values)."), TargetHelp),
			TEXT(",\"filter\":{\"type\":\"string\"},\"functions\":{\"type\":\"boolean\"},\"components\":{\"type\":\"boolean\"},\"max_value_chars\":{\"type\":\"integer\"}"), TEXT("")),
		&ToolDescribeObject});

	FMcpToolRegistrar RegisterSetProperty({
		TEXT("set_property"),
		Schema(TEXT("set_property"),
			*FString::Printf(TEXT("Set any property of a game object directly, by name; struct members by a dotted path (mSomeStruct.Member). value is Unreal text format, as describe_object shows values. Returns the value before and after. Setting a value skips whatever the game would do when a player changes it; call_function reaches the game's own setter where there is one. %s"), TargetHelp),
			TEXT(",\"property\":{\"type\":\"string\"},\"value\":{\"type\":\"string\"}"), TEXT(",\"required\":[\"property\",\"value\"]")),
		&ToolSetProperty});

	FMcpToolRegistrar RegisterCallFunction({
		TEXT("call_function"),
		Schema(TEXT("call_function"),
			*FString::Printf(TEXT("Call any reflected function of a game object (describe_object with functions:true lists them), such as a machine's SetPendingPotential or a subsystem's purchase or unlock functions. args: {parameterName: value} in Unreal text format (numbers and booleans may be plain JSON); parameters left out take their zero value and are listed. Returns the return value and out parameters. %s"), TargetHelp),
			TEXT(",\"function\":{\"type\":\"string\"},\"args\":{\"type\":\"object\"}"), TEXT(",\"required\":[\"function\"]")),
		&ToolCallFunction});
}
