// In-game chat: read what is in the chat, and write messages into it under any sender name,
// as a player message, a system message, an ADA message or a custom one.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "FGChatManager.h"

namespace
{
	const TCHAR* TypeName(EFGChatMessageType Type)
	{
		switch (Type)
		{
		case EFGChatMessageType::CMT_PlayerMessage: return TEXT("player");
		case EFGChatMessageType::CMT_SystemMessage: return TEXT("system");
		case EFGChatMessageType::CMT_AdaMessage: return TEXT("ada");
		case EFGChatMessageType::CMT_CustomMessage: return TEXT("custom");
		}
		return TEXT("unknown");
	}

	bool TypeFromName(const FString& Name, EFGChatMessageType& Out)
	{
		for (const EFGChatMessageType Type : {EFGChatMessageType::CMT_PlayerMessage, EFGChatMessageType::CMT_SystemMessage, EFGChatMessageType::CMT_AdaMessage, EFGChatMessageType::CMT_CustomMessage})
		{
			if (Name.Equals(TypeName(Type), ESearchCase::IgnoreCase))
			{
				Out = Type;
				return true;
			}
		}
		return false;
	}

	FMcpToolResult ToolReadChat(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		double Since = -1;
		McpGame::ReadNumber(Args, TEXT("since"), Since);
		double Limit = 50;
		McpGame::ReadNumber(Args, TEXT("limit"), Limit);

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, Since, Limit, &Result]()
		{
			AFGChatManager* Chat = AFGChatManager::Get(World);
			if (!Chat)
			{
				Result = McpGame::Error(TEXT("chat unavailable"));
				return;
			}
			TArray<FChatMessageStruct> Messages;
			Chat->GetReceivedChatMessages(Messages);
			TArray<TSharedPtr<FJsonValue>> Out;
			const int32 First = FMath::Max(0, Messages.Num() - static_cast<int32>(Limit));
			for (int32 I = First; I < Messages.Num(); ++I)
			{
				const FChatMessageStruct& M = Messages[I];
				if (M.ServerTimeStamp <= Since)
				{
					continue;
				}
				const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
				Item->SetNumberField(TEXT("time"), M.ServerTimeStamp);
				Item->SetStringField(TEXT("type"), TypeName(M.MessageType));
				Item->SetStringField(TEXT("sender"), M.MessageSender.ToString());
				Item->SetStringField(TEXT("text"), M.MessageText.ToString());
				Item->SetObjectField(TEXT("senderColor"), McpGame::ColorToJson(M.MessageSenderColor));
				Item->SetBoolField(TEXT("fromLocalPlayer"), M.bIsLocalPlayerMessage);
				Out.Add(MakeShared<FJsonValueObject>(Item));
			}
			const TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
			Obj->SetArrayField(TEXT("messages"), Out);
			Obj->SetNumberField(TEXT("serverTime"), World->GetTimeSeconds());
			Result = McpGame::Ok(Obj);
		});
		return Result;
	}

	FMcpToolResult ToolSendChat(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FString Text;
		if (!Args->TryGetStringField(TEXT("text"), Text))
		{
			return McpGame::Error(TEXT("text required"));
		}
		FString Sender = TEXT("Claude");
		Args->TryGetStringField(TEXT("sender"), Sender);
		FString TypeArg = TEXT("player");
		Args->TryGetStringField(TEXT("type"), TypeArg);
		EFGChatMessageType Type;
		if (!TypeFromName(TypeArg, Type))
		{
			return McpGame::Error(FString::Printf(TEXT("type \"%s\" is not player, system, ada or custom"), *TypeArg));
		}
		FLinearColor Color = FLinearColor(0.85f, 0.55f, 0.35f);
		if (Args->HasField(TEXT("color")))
		{
			FString ColorError;
			if (!McpGame::ColorFromJson(Args->TryGetField(TEXT("color")), Color, ColorError))
			{
				return McpGame::Error(FString::Printf(TEXT("color: %s"), *ColorError));
			}
		}

		FMcpToolResult Result = McpGame::Error(TEXT("game thread timeout"));
		McpGame::RunOnGameThread([World, Text, Sender, Type, Color, &Result]()
		{
			AFGChatManager* Chat = AFGChatManager::Get(World);
			if (!Chat)
			{
				Result = McpGame::Error(TEXT("chat unavailable"));
				return;
			}
			FChatMessageStruct Message;
			Message.MessageText = FText::FromString(Text);
			Message.MessageType = Type;
			Message.MessageSender = FText::FromString(Sender);
			Message.MessageSenderColor = Color;
			Chat->BroadcastChatMessage(Message, nullptr);
			const TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
			Obj->SetBoolField(TEXT("sent"), true);
			Obj->SetStringField(TEXT("type"), TypeName(Type));
			Obj->SetStringField(TEXT("sender"), Sender);
			Obj->SetNumberField(TEXT("serverTime"), World->GetTimeSeconds());
			Result = McpGame::Ok(Obj);
		});
		return Result;
	}

	FMcpToolRegistrar RegisterReadChat({
		TEXT("read_chat"),
		LR"json({"name":"read_chat","description":"Messages in the in-game chat, oldest first: time (server seconds), type (player, system, ada, custom), sender, text, sender colour, whether the local player sent it. Args: since (a time from an earlier reply: only newer messages), limit (default 50, newest kept). Also returns the current serverTime.","inputSchema":{"type":"object","properties":{"since":{"type":"number"},"limit":{"type":"integer"}}}})json",
		&ToolReadChat});

	FMcpToolRegistrar RegisterSendChat({
		TEXT("send_chat"),
		LR"json({"name":"send_chat","description":"Write a message into the in-game chat, shown to every player. Args: text (required), sender (default \"Claude\"), type (player [default], system, ada, custom: how the game formats it), color (sender colour: \"#RRGGBB\" or [r,g,b]).","inputSchema":{"type":"object","properties":{"text":{"type":"string"},"sender":{"type":"string"},"type":{"type":"string","enum":["player","system","ada","custom"]},"color":{}},"required":["text"]}})json",
		&ToolSendChat});
}
