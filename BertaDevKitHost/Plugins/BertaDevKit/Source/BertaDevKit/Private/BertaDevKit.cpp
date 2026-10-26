#include "BertaDevKit.h"

#include "Debug/BertaScreenStats.h"
#include "GameplayTagsManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"

void FBertaDevKitModule::StartupModule()
{
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("BertaDevKit"));
	checkf(Plugin.IsValid(), TEXT("The loaded BertaDevKit module must have a discoverable plugin descriptor."));

	// Ordinary code plugins do not automatically import their Config/Tags directory.
	// Default startup precedes PostEngineInit, when the tag manager finalizes native tags.
	UGameplayTagsManager::Get().AddTagIniSearchPath(FPaths::Combine(Plugin->GetBaseDir(), TEXT("Config/Tags")));
}

void FBertaDevKitModule::ShutdownModule()
{
	UBertaScreenStats::Shutdown();
}

// Registers this module with the Unreal Engine module system.
// The first argument must match the module Name in BertaDevKit.uplugin.
// The second argument is the implementation class.
IMPLEMENT_MODULE(FBertaDevKitModule,
                 BertaDevKit)
