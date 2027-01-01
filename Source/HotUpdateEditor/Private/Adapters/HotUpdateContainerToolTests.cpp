// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Adapters/HotUpdateContainerToolAdapter.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopedTemporaryDirectory.h"
#include "Templates/SharedPointer.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateContainerOptionsTest, "HotUpdate.Core.Config.Container.Options",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateContainerOptionsTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateContainerAdapter;
	FHotUpdateIoStoreConfig Legacy;
	const FHotUpdateContainerOptions Defaults;
	TestTrue(TEXT("Pak/Oodle/4 defaults"), FromLegacy(Legacy) == Defaults);

	Legacy.ContainerName = TEXT("Chunk_2");
	Legacy.CompressionFormat = TEXT("Zlib");
	Legacy.CompressionLevel = 9;
	Legacy.bUseIoStore = true;
	Legacy.EncryptionKey = TEXT("source-marker");
	TestTrue(TEXT("Key alone requires local input"), FromLegacy(Legacy).bRequiresLocalKey);
	Legacy.bEncryptIndex = true;
	const FHotUpdateContainerOptions Options = FromLegacy(Legacy);
	Legacy.EncryptionKey.Reset();
	TestTrue(TEXT("No key material in options; flag still requires key"), FromLegacy(Legacy) == Options);
	TestTrue(TEXT("Explicit options"), Options.ContainerName == TEXT("Chunk_2") && Options.CompressionFormat == TEXT("Zlib")
		&& Options.CompressionLevel == 9 && Options.bEncryptIndex && !Options.bEncryptContent
		&& Options.bRequiresLocalKey && Options.Mode == EHotUpdateBuildContainerMode::IoStore);

	FHotUpdateIoStoreConfig Out;
	Out.ContainerName = TEXT("Unchanged");
	Out.EncryptionKey = TEXT("previous-marker");
	const FHotUpdateContainerOptions Before = FromLegacy(Out);
	TestFalse(TEXT("No fallback to previous key"), ToLegacy(Options, {}, Out));
	FHotUpdateContainerOptions Unresolved = Options;
	Unresolved.Mode = EHotUpdateBuildContainerMode::ProjectDefault;
	TestFalse(TEXT("No implicit Pak fallback"), ToLegacy(Unresolved, TEXT("local-marker"), Out));
	TestTrue(TEXT("Failure leaves output intact"), FromLegacy(Out) == Before && Out.EncryptionKey == TEXT("previous-marker"));
	TestTrue(TEXT("Explicit local input"), ToLegacy(Options, TEXT("local-marker"), Out));
	TestTrue(TEXT("Only this task's marker"), FromLegacy(Out) == Options && Out.EncryptionKey == TEXT("local-marker"));
	TestTrue(TEXT("Default name may be derived later"), ToLegacy(Defaults, TEXT("unused-marker"), Out));
	TestTrue(TEXT("Clear stale key; do not inject unused key"), FromLegacy(Out) == Defaults && Out.EncryptionKey.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateContainerFilesTest, "HotUpdate.Core.Config.Container.Files",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateContainerFilesTest::RunTest(const FString& Parameters)
{
	UE::FScopedTemporaryDirectory Temp;
	if (!TestTrue(TEXT("Isolated fixture"), Temp.IsValid()))
	{
		return false;
	}
	FHotUpdateContainerToolInput Input;
	Input.Options.ContainerName = TEXT("Patch_1.2.3_P");
	Input.OutputPath = Temp.GetPath() / Input.Options.ContainerName;
	Input.CookedPlatformDir = Temp.GetPath() / TEXT("Windows");
	Input.AssetPaths = { TEXT("/Game/Hero") };
	const FString Pak = Input.OutputPath + TEXT(".pak");
	const auto Write = [](const FString& Path, const FString& Data)
	{
		return FFileHelper::SaveStringToFile(Data, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	};
	if (!TestTrue(TEXT("Create Pak fixture"), Write(Pak, TEXT("pak"))))
	{
		return false;
	}

	FHotUpdateIoStoreResult Reply;
	Reply.bSuccess = true;
	Reply.UtocPath = Pak;
	Reply.ContainerSize = 3;
	Reply.FileCount = 1;
	int32 Calls = 0;
	const FString Dummy = FString::ChrN(64, TEXT('0'));
	TSharedRef<IHotUpdateContainerTool> Tool = MakeShared<FHotUpdateContainerToolAdapter>(Dummy,
		[&](const TArray<FString>& Paths, const FString& Output, const FHotUpdateIoStoreConfig& Config, const FString& Cooked)
		{
			++Calls;
			TestTrue(TEXT("Pass paths unchanged"), Paths == Input.AssetPaths && Output == Input.OutputPath && Cooked == Input.CookedPlatformDir);
			TestTrue(TEXT("Pass resolved options"), HotUpdateContainerAdapter::FromLegacy(Config) == Input.Options);
			TestTrue(TEXT("Use task-local input only on request"), Input.Options.bRequiresLocalKey
				? Config.EncryptionKey == Dummy : Config.EncryptionKey.IsEmpty());
			return Reply;
		});
	FHotUpdateContainerToolResult Result = Tool->Build(Input);
	TestTrue(TEXT("Pak in legacy UtocPath"), Result.bSuccess && Result.Files.Num() == 1
		&& Result.Files[0].Path == Pak && Result.Files[0].Size == 3);
	Input.Options.Mode = EHotUpdateBuildContainerMode::IoStore;
	Input.AssetPaths = { TEXT("/Game/Data/tuning.json") };
	Input.CookedPlatformDir.Reset();
	Result = Tool->Build(Input);
	TestTrue(TEXT("Non-assets only remain Pak"), Result.bSuccess && Result.Files.Num() == 1 && Result.Files[0].Path == Pak);

	Input.AssetPaths.Add(TEXT("/Game/Hero"));
	Input.CookedPlatformDir = Temp.GetPath() / TEXT("Windows");
	Input.Options.bEncryptContent = true;
	Input.Options.bRequiresLocalKey = true;
	Reply.FileCount = 2;
	TestFalse(TEXT("Pak alone cannot stand in for an IoStore package"), Tool->Build(Input).bSuccess);
	Reply.UtocPath = Input.OutputPath + TEXT(".utoc");
	Reply.UcasPath = Input.OutputPath + TEXT(".ucas");
	Reply.ContainerSize = 11;
	Result = Tool->Build(Input);
	TestTrue(TEXT("Success without companion files is rejected"), !Result.bSuccess && Result.Files.IsEmpty());
	if (!TestTrue(TEXT("Create IoStore fixtures"), Write(Reply.UtocPath, TEXT("utoc")) && Write(Reply.UcasPath, TEXT("ucas"))))
	{
		return false;
	}
	Result = Tool->Build(Input);
	TestTrue(TEXT("IoStore trio and input count"), Result.bSuccess && Result.FileCount == 2 && Result.ContainerSize == 11
		&& Result.Files.Num() == 3 && Result.Files[0].Path == Pak && Result.Files[1].Path == Reply.UtocPath
		&& Result.Files[2].Path == Reply.UcasPath && Result.Files[1].Size == 4 && Result.Files[2].Size == 4);
	Reply.bSuccess = false;
	Reply.ErrorMessage = Dummy;
	Result = Tool->Build(Input);
	TestTrue(TEXT("No stale files or raw tool error"), !Result.bSuccess && Result.Files.IsEmpty()
		&& !Result.ErrorMessage.IsEmpty() && !Result.ErrorMessage.Contains(Dummy));
	TestEqual(TEXT("One legacy call per build"), Calls, 6);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateContainerRejectTest, "HotUpdate.Core.Config.Container.RejectInvalid",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateContainerRejectTest::RunTest(const FString& Parameters)
{
	int32 Calls = 0;
	const auto Stub = [&Calls](const auto&...) { ++Calls; return FHotUpdateIoStoreResult(); };
	FHotUpdateContainerToolAdapter Tool({}, Stub);
	FHotUpdateContainerToolInput Input;
	Input.AssetPaths = { TEXT("/Game/Data/tuning.json") };
	Input.OutputPath = TEXT("Output/Chunk");
	const auto Reject = [&](const TCHAR* Reason)
	{
		const FHotUpdateContainerToolResult Result = Tool.Build(Input);
		TestTrue(Reason, !Result.bSuccess && !Result.ErrorMessage.IsEmpty() && Result.Files.IsEmpty());
	};
	Reject(TEXT("Missing execution name"));
	Input.Options.ContainerName = TEXT("../Chunk");
	Reject(TEXT("Invalid name"));
	Input.Options.ContainerName = TEXT("Chunk");
	Input.Options.Mode = EHotUpdateBuildContainerMode::ProjectDefault;
	Reject(TEXT("Unresolved mode"));
	Input.Options.Mode = static_cast<EHotUpdateBuildContainerMode>(255);
	Reject(TEXT("Unknown mode"));
	Input.Options.Mode = EHotUpdateBuildContainerMode::Pak;
	Input.Options.CompressionLevel = 10;
	Reject(TEXT("Invalid level"));
	Input.Options.CompressionLevel = 4;
	Input.Options.CompressionFormat = TEXT("Unsupported");
	Reject(TEXT("Invalid format"));
	Input.Options.CompressionFormat = TEXT("None");
	Input.Options.bEncryptContent = true;
	Reject(TEXT("Encryption without local key"));
	FHotUpdateContainerToolAdapter InvalidKey(TEXT("invalid-marker"), Stub);
	TestFalse(TEXT("Malformed local input"), InvalidKey.Build(Input).bSuccess);
	Input.Options.bEncryptContent = false;
	Input.AssetPaths = { TEXT("/Game/Hero") };
	Reject(TEXT("No fallback to source asset"));
	Input.AssetPaths.Reset();
	Reject(TEXT("Empty input"));
	TestEqual(TEXT("No generator started"), Calls, 0);
	return true;
}

#endif
