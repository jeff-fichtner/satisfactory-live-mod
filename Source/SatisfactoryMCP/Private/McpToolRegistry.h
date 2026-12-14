#pragma once

#include "CoreMinimal.h"
#include "McpTools.h"

class FJsonObject;

/** A tool defined in its own source file, listed and dispatched alongside the built-in tools. */
struct FMcpExtraTool
{
	/** The tool's name in tools/call. */
	FString Name;

	/** The tool's tools/list entry: {"name":...,"description":...,"inputSchema":...}. */
	FString SchemaJson;

	/** Runs the tool on the server thread; game state is reached through McpGame::RunOnGameThread. */
	TFunction<FMcpToolResult(const TSharedPtr<FJsonObject>&)> Run;
};

/** Every extra tool, in the order their source files registered them. */
TArray<FMcpExtraTool>& GetMcpExtraTools();

/** Declared at file scope in a tool's source file, it adds the tool to GetMcpExtraTools() when the module loads. */
struct FMcpToolRegistrar
{
	explicit FMcpToolRegistrar(FMcpExtraTool Tool)
	{
		GetMcpExtraTools().Add(MoveTemp(Tool));
	}
};
