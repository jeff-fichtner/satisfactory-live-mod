#include "McpToolRegistry.h"

TArray<FMcpExtraTool>& GetMcpExtraTools()
{
	static TArray<FMcpExtraTool> Tools;
	return Tools;
}
