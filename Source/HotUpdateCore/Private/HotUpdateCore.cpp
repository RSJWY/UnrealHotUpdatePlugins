// Copyright czm. All Rights Reserved.

#include "HotUpdateCore.h"
#include "Logging/LogMacros.h"
#include "Modules/ModuleManager.h"

DEFINE_LOG_CATEGORY(LogHotUpdateCore);

class FHotUpdateCoreModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		UE_LOG(LogHotUpdateCore, Log, TEXT("HotUpdateCore module started"));
	}
};

IMPLEMENT_MODULE(FHotUpdateCoreModule, HotUpdateCore)
