// Feedback inside the game: play any of the game's sounds, and show messages on screen as a
// short notification or as a popup the player closes.
//
// The game's sounds are Wwise events (AkAudioEvent assets). They are posted through the event's
// own reflected functions, so this module does not link the Wwise plugin.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "FGBlueprintFunctionLibrary.h"
#include "FGHUD.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "Modules/ModuleManager.h"
#include "Sound/SoundBase.h"
#include "UI/FGGameUI.h"
#include "UI/FGPopupWidget.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"

namespace
{
	UClass* AkEventClass()
	{
		return FindObject<UClass>(nullptr, TEXT("/Script/AkAudio.AkAudioEvent"));
	}

	struct FSoundEntry
	{
		FString Name;
		FString Path;
		FString Kind;
		bool bLoaded = false;
	};

	// Every Wwise event and Unreal sound the game knows of: loaded objects first, then the cooked
	// asset registry for those not loaded yet. Filter is a case-insensitive substring of the name
	// or path; empty matches all.
	TArray<FSoundEntry> FindSounds(const FString& Filter)
	{
		TArray<FSoundEntry> Out;
		TSet<FString> Seen;
		UClass* AkClass = AkEventClass();

		auto Matches = [&Filter](const FString& Name, const FString& Path)
		{
			return Filter.IsEmpty() || Name.Contains(Filter, ESearchCase::IgnoreCase) || Path.Contains(Filter, ESearchCase::IgnoreCase);
		};

		for (TObjectIterator<UObject> It; It; ++It)
		{
			UObject* Obj = *It;
			if (!Obj || Obj->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
			{
				continue;
			}
			const bool bAk = AkClass && Obj->IsA(AkClass);
			const bool bSound = Obj->IsA(USoundBase::StaticClass());
			if (!bAk && !bSound)
			{
				continue;
			}
			const FString Path = Obj->GetPathName();
			if (Seen.Contains(Path) || !Matches(Obj->GetName(), Path))
			{
				continue;
			}
			Seen.Add(Path);
			Out.Add({Obj->GetName(), Path, bAk ? TEXT("wwise") : TEXT("unreal"), true});
		}

		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		TArray<FAssetData> Assets;
		Registry.GetAssetsByClass(FTopLevelAssetPath(TEXT("/Script/AkAudio"), TEXT("AkAudioEvent")), Assets, true);
		for (const FAssetData& Asset : Assets)
		{
			const FString Path = Asset.GetObjectPathString();
			const FString Name = Asset.AssetName.ToString();
			if (Seen.Contains(Path) || !Matches(Name, Path))
			{
				continue;
			}
			Seen.Add(Path);
			Out.Add({Name, Path, TEXT("wwise"), false});
		}
		Out.Sort([](const FSoundEntry& A, const FSoundEntry& B) { return A.Name < B.Name; });
		return Out;
	}

	// The sound named by Query: an object path loads directly; otherwise the exact name wins,
	// then the shortest name containing Query.
	UObject* ResolveSound(const FString& Query, TArray<FString>& OutCandidates)
	{
		if (Query.StartsWith(TEXT("/")))
		{
			return LoadObject<UObject>(nullptr, *Query);
		}
		const TArray<FSoundEntry> Found = FindSounds(Query);
		const FSoundEntry* Best = nullptr;
		for (const FSoundEntry& E : Found)
		{
			if (E.Name.Equals(Query, ESearchCase::IgnoreCase))
			{
				Best = &E;
				break;
			}
			if (!Best || E.Name.Len() < Best->Name.Len())
			{
				Best = &E;
			}
		}
		for (int32 i = 0; i < Found.Num() && OutCandidates.Num() < 12; ++i)
		{
			OutCandidates.Add(Found[i].Path);
		}
		return Best ? LoadObject<UObject>(nullptr, *Best->Path) : nullptr;
	}

	// Calls a reflected function with every parameter at its default, after SetParam has had the
	// chance to fill each one. Returns the int32 return value, or 0 when there is none.
	int32 CallReflected(UObject* Obj, UFunction* Fn, TFunctionRef<void(FProperty*, void*)> SetParam)
	{
		TArray<uint8> Buffer;
		Buffer.SetNumZeroed(FMath::Max<int32>(Fn->ParmsSize, 1));
		void* Params = Buffer.GetData();
		for (TFieldIterator<FProperty> It(Fn); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			It->InitializeValue_InContainer(Params);
		}
		for (TFieldIterator<FProperty> It(Fn); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			if (!It->HasAnyPropertyFlags(CPF_ReturnParm))
			{
				SetParam(*It, Params);
			}
		}
		Obj->ProcessEvent(Fn, Params);
		int32 Ret = 0;
		for (TFieldIterator<FProperty> It(Fn); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			if (It->HasAnyPropertyFlags(CPF_ReturnParm))
			{
				if (FIntProperty* IntProp = CastField<FIntProperty>(*It))
				{
					Ret = IntProp->GetPropertyValue_InContainer(Params);
				}
			}
			It->DestroyValue_InContainer(Params);
		}
		return Ret;
	}

	FMcpToolResult ToolListSounds(const TSharedPtr<FJsonObject>& Args)
	{
		FString Filter;
		Args->TryGetStringField(TEXT("filter"), Filter);
		double Limit = 100;
		McpGame::ReadNumber(Args, TEXT("limit"), Limit);

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([Filter, Limit, &Result]()
		{
			const TArray<FSoundEntry> Found = FindSounds(Filter);
			TArray<TSharedPtr<FJsonValue>> List;
			for (int32 i = 0; i < Found.Num() && i < (int32)Limit; ++i)
			{
				TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
				E->SetStringField(TEXT("name"), Found[i].Name);
				E->SetStringField(TEXT("path"), Found[i].Path);
				E->SetStringField(TEXT("kind"), Found[i].Kind);
				E->SetBoolField(TEXT("loaded"), Found[i].bLoaded);
				List.Add(MakeShared<FJsonValueObject>(E));
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetNumberField(TEXT("matched"), Found.Num());
			Out->SetArrayField(TEXT("sounds"), List);
			Result = McpGame::Ok(Out);
		}, 60.f);
		return Result;
	}

	FMcpToolResult ToolPlaySound(const TSharedPtr<FJsonObject>& Args)
	{
		FString Query;
		if (!Args->TryGetStringField(TEXT("sound"), Query) || Query.IsEmpty())
		{
			return McpGame::Error(TEXT("sound (a name from list_sounds, a part of one, or an object path) required"));
		}
		FVector AtCm = FVector::ZeroVector;
		const bool bAt = McpGame::ReadPoint(Args, TEXT(""), AtCm);
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, Query, bAt, AtCm, &Result]()
		{
			TArray<FString> Candidates;
			UObject* Sound = ResolveSound(Query, Candidates);
			if (!Sound)
			{
				TSharedRef<FJsonObject> Err = MakeShared<FJsonObject>();
				Err->SetStringField(TEXT("error"), FString::Printf(TEXT("no sound matched '%s'"), *Query));
				Result = McpGame::Ok(Err);
				Result.bIsError = true;
				return;
			}
			APlayerController* PC = World->GetFirstPlayerController();
			APawn* Pawn = PC ? PC->GetPawn() : nullptr;
			int32 PlayingId = 0;
			FString Kind;

			if (USoundBase* UeSound = Cast<USoundBase>(Sound))
			{
				Kind = TEXT("unreal");
				if (bAt)
				{
					UGameplayStatics::PlaySoundAtLocation(World, UeSound, AtCm);
				}
				else
				{
					UGameplayStatics::PlaySound2D(World, UeSound);
				}
			}
			else
			{
				Kind = TEXT("wwise");
				UFunction* Fn = Sound->FindFunction(bAt || !Pawn ? FName(TEXT("PostAtLocation")) : FName(TEXT("PostOnActor")));
				if (!Fn)
				{
					Result = McpGame::Error(FString::Printf(TEXT("%s is not a sound the game can play"), *Sound->GetPathName()));
					return;
				}
				const FVector Where = bAt ? AtCm : (Pawn ? Pawn->GetActorLocation() : FVector::ZeroVector);
				PlayingId = CallReflected(Sound, Fn, [Pawn, World, Where](FProperty* Prop, void* Params)
				{
					const FString Name = Prop->GetName();
					if (FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Prop))
					{
						if (Name == TEXT("Actor"))
						{
							ObjProp->SetObjectPropertyValue_InContainer(Params, Pawn);
						}
						else if (Name == TEXT("WorldContextObject"))
						{
							ObjProp->SetObjectPropertyValue_InContainer(Params, World);
						}
					}
					else if (FStructProperty* StructProp = CastField<FStructProperty>(Prop))
					{
						if (StructProp->Struct == TBaseStructure<FVector>::Get())
						{
							*StructProp->ContainerPtrToValuePtr<FVector>(Params) = Where;
						}
					}
					else if (FBoolProperty* BoolProp = CastField<FBoolProperty>(Prop))
					{
						BoolProp->SetPropertyValue_InContainer(Params, true);
					}
				});
			}

			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetStringField(TEXT("played"), Sound->GetPathName());
			Out->SetStringField(TEXT("kind"), Kind);
			if (Kind == TEXT("wwise"))
			{
				// 0 means Wwise did not start it (an event whose sound bank is not loaded).
				Out->SetNumberField(TEXT("playingId"), PlayingId);
			}
			Out->SetObjectField(TEXT("at"), McpGame::PointToJson(bAt ? AtCm : (Pawn ? Pawn->GetActorLocation() : FVector::ZeroVector)));
			Out->SetStringField(TEXT("on"), bAt ? TEXT("location") : TEXT("player"));
			if (Candidates.Num() > 1)
			{
				TArray<TSharedPtr<FJsonValue>> Others;
				for (const FString& C : Candidates)
				{
					Others.Add(MakeShared<FJsonValueString>(C));
				}
				Out->SetArrayField(TEXT("alsoMatched"), Others);
			}
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolResult ToolNotify(const TSharedPtr<FJsonObject>& Args)
	{
		FString Text;
		if (!Args->TryGetStringField(TEXT("text"), Text) || Text.IsEmpty())
		{
			return McpGame::Error(TEXT("text required"));
		}
		FString Kind = TEXT("toast");
		Args->TryGetStringField(TEXT("kind"), Kind);
		FString Title = TEXT("Claude");
		Args->TryGetStringField(TEXT("title"), Title);
		if (Kind != TEXT("toast") && Kind != TEXT("popup"))
		{
			return McpGame::Error(TEXT("kind is toast or popup"));
		}
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, Text, Kind, Title, &Result]()
		{
			APlayerController* PC = World->GetFirstPlayerController();
			if (!PC)
			{
				Result = McpGame::Error(TEXT("no local player"));
				return;
			}
			if (Kind == TEXT("popup"))
			{
				UFGBlueprintFunctionLibrary::AddPopupWithCloseDelegate(PC, FText::FromString(Title), FText::FromString(Text), FPopupClosed());
			}
			else
			{
				AFGHUD* Hud = Cast<AFGHUD>(PC->GetHUD());
				UFGGameUI* Ui = Hud ? Hud->GetGameUI() : nullptr;
				if (!Ui)
				{
					Result = McpGame::Error(TEXT("the game's UI is not up"));
					return;
				}
				Ui->ShowTextNotification(FText::FromString(Text));
			}
			TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
			Out->SetStringField(TEXT("shown"), Kind);
			Out->SetStringField(TEXT("text"), Text);
			Result = McpGame::Ok(Out);
		});
		return Result;
	}

	FMcpToolRegistrar RegisterListSounds({
		TEXT("list_sounds"),
		LR"json({"name":"list_sounds","description":"Sounds the game can play: its Wwise events (loaded ones and those in the cooked asset registry) and any loaded Unreal sounds. Each has name, path, kind (wwise or unreal) and whether it is loaded. Args: filter (part of the name or path, any case), limit (default 100). Returns matched (the full count) and sounds.","inputSchema":{"type":"object","properties":{"filter":{"type":"string"},"limit":{"type":"integer"}}}})json",
		&ToolListSounds});

	FMcpToolRegistrar RegisterPlaySound({
		TEXT("play_sound"),
		LR"json({"name":"play_sound","description":"Play one of the game's sounds, heard in the game. Args: sound (required: a name from list_sounds, a part of one [the exact name wins, else the shortest containing it], or an object path), x,y,z (meters: play it there; without them it plays on the player). Returns played (the path), kind, playingId for Wwise events (0 means Wwise did not start it), at and on.","inputSchema":{"type":"object","properties":{"sound":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["sound"]}})json",
		&ToolPlaySound});

	FMcpToolRegistrar RegisterNotify({
		TEXT("notify"),
		LR"json({"name":"notify","description":"Show a message on the player's screen. Args: text (required), kind (toast [default]: the game's short text notification, gone by itself; popup: a dialog with an OK button the player closes, which takes the mouse until closed), title (popup title, default \"Claude\"). For a message kept in the chat log use send_chat.","inputSchema":{"type":"object","properties":{"text":{"type":"string"},"kind":{"type":"string","enum":["toast","popup"]},"title":{"type":"string"}},"required":["text"]}})json",
		&ToolNotify});
}
