// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Cooker/HotUpdateCooker.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopedTemporaryDirectory.h"
#include "Snapshot/SourceFileReader.h"
#include "Tests/PatchAnalysisFixture.h"

namespace HotUpdateCookerTests
{
	using ECook = EHotUpdatePatchCookMode;
	using EFormat = EHotUpdateBuildContainerMode;
	using EPlatform = EHotUpdateBuildPlatform;
	using ETexture = EHotUpdateBuildTextureFormat;

	static bool Has(const FHotUpdateCookResult& Result, FName Code, const FString& Key = {})
	{
		return Result.Diagnostics.ContainsByPredicate([&](const auto& D)
		{
			return D.Code == Code && (Key.IsEmpty() || D.ResourceKey == Key) && !D.Remedy.IsEmpty();
		});
	}

	struct FFixture
	{
		UE::FScopedTemporaryDirectory Temp;
		FHotUpdateCookEnvironment Env;
		FHotUpdateCookRequest Request;
		FHotUpdateNativeCommand Command;
		int32 Calls = 0;
		int32 Code = 0;
		bool bLaunch = true;
		TArray<FString> Products;
		TFunction<void()> DuringRun;

		bool Save(const FString& File, const FString& Value) const
		{
			return Temp.IsValid() && FPaths::IsUnderDirectory(File, Temp.GetPath())
				&& IFileManager::Get().MakeDirectory(*FPaths::GetPath(File), true)
				&& FFileHelper::SaveStringToFile(Value, *File, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		}

		bool Init()
		{
			if (!Temp.IsValid()) return false;
			const FString Root = FPaths::ConvertRelativePathToFull(Temp.GetPath()) / TEXT("工程 Test & 100%");
			Env.ProjectFile = Root / TEXT("Sample.uproject");
			Env.EngineDir = Root / TEXT("引擎 Test/Engine");
			Env.EngineVersion = TEXT("5.9.0");
			Env.BuildOptionsDigest = TEXT("cook-options");
			Request.Mode = ECook::Incremental;
			auto& Asset = Request.Packages.AddDefaulted_GetRef();
			Asset.Key = TEXT("/Game/Test/英雄");
			Asset.LocalSourcePath = Root / TEXT("Content/Test/英雄.uasset");
			Asset.DirectDependencies.Add({ TEXT("/Game/Maps/Start") });
			Asset.bDependenciesComplete = true;
			auto& Map = Request.Packages.AddDefaulted_GetRef();
			Map.Key = TEXT("/Game/Maps/Start");
			Map.LocalSourcePath = Root / TEXT("Content/Maps/Start.umap");
			Map.bDependenciesComplete = true;
			Products = { TEXT("Content/Test/英雄.uasset"), TEXT("Content/Maps/Start.umap") };
			return Save(Env.ProjectFile, TEXT("{}")) && Save(Root / TEXT("Config/DefaultGame.ini"), TEXT("option=0"))
				&& Save(Request.Packages[0].LocalSourcePath, TEXT("asset")) && Save(Map.LocalSourcePath, TEXT("map"));
		}

		FString Cache() const { return FHotUpdateCooker::GetCachePath(Env, Request); }
		FString Path(const FString& Product) const { return Command.OutputDirectory / TEXT("Sample") / Product; }
		void IoStore()
		{
			Request.Format = EFormat::IoStore;
			Products.Add(TEXT("Metadata/packagestore.manifest"));
			Products.Add(TEXT("Metadata/scriptobjects.bin"));
		}

		FHotUpdateCooker::FRunTool Runner()
		{
			return [this](const FHotUpdateNativeCommand& In, int32& Exit, TFunctionRef<void(const FString&)> Log)
			{
				Command = In;
				++Calls;
				if (!bLaunch) return false;
				Log(TEXT("LogCook: Warning: -cryptokeys=DO_NOT_LOG ") + Env.ProjectFile);
				Exit = Code;
				for (const auto& Product : Products)
				{
					if (!Save(Path(Product), TEXT("cooked"))) Exit = 99;
				}
				if (DuringRun) DuringRun();
				return true;
			};
		}

		FHotUpdateCookResult Cook() { return FHotUpdateCooker::Cook(Env, Request, Runner()); }
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateCookFailureTest, "HotUpdate.Core.Cooker.RejectPartialAndOld",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateCookFailureTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateCookerTests;
	FFixture F;
	if (!TestTrue(TEXT("独立工程"), F.Init())) return false;
	F.Products.SetNum(1);
	auto R = F.Cook();
	TestTrue(TEXT("退出 0 缺地图"), !R.bSuccess && R.Tool.Succeeded()
		&& Has(R, TEXT("MissingCookOutput"), TEXT("/Game/Maps/Start.umap")));
	TestFalse(TEXT("不签发部分结果"), FPaths::FileExists(F.Cache()));
	F.Products.Reset();
	F.Code = 1;
	R = F.Cook();
	TestTrue(TEXT("退出 1 留下旧资产仍失败，同时列出缺失键"), !R.bSuccess && R.Tool.bLaunched && R.Tool.ExitCode == 1
		&& Has(R, TEXT("CookToolFailed")) && Has(R, TEXT("MissingCookOutput"), TEXT("/Game/Maps/Start.umap")));
	TestTrue(TEXT("保留旧文件"), FPaths::FileExists(F.Path(TEXT("Content/Test/英雄.uasset"))));
	TestTrue(TEXT("补齐旧目标"), F.Save(F.Path(TEXT("Content/Maps/Start.umap")), TEXT("old")));
	TestFalse(TEXT("非零且所有旧文件都在仍失败"), F.Cook().bSuccess);
	F.Code = 0;
	R = F.Cook();
	TestTrue(TEXT("退出 0 未写任何目标，文件存在不证明本次成功"), !R.bSuccess && Has(R, TEXT("StaleCookOutput")));
	F.bLaunch = false;
	R = F.Cook();
	TestTrue(TEXT("启动失败不混同进程退出"), !R.bSuccess && !R.Tool.bLaunched && R.Tool.ExitCode == INDEX_NONE);
	TestEqual(TEXT("每次只尝试一次"), F.Calls, 5);
	TestTrue(TEXT("未返回可提交证据"), R.Checks.CookInputDigest.IsEmpty() && R.Checks.VerifiedCookOutputs.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateCookModesTest, "HotUpdate.Core.Cooker.ModesAndArguments",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateCookModesTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateCookerTests;
	FFixture F;
	if (!TestTrue(TEXT("独立工程"), F.Init())) return false;
	auto Empty = F.Request;
	Empty.Packages.Reset();
	for (ECook Mode : { ECook::Incremental, ECook::Full, ECook::Skip })
	{
		Empty.Mode = Mode;
		TestFalse(TEXT("空的计划目标不能启动工具或签发证明"), FHotUpdateCooker::Cook(F.Env, Empty, F.Runner()).bSuccess);
	}
	Empty.Mode = ECook::None;
	Empty.Format = EFormat::IoStore;
	TestTrue(TEXT("UFS 不需要任何 Cook 目录或元数据"), FHotUpdateCooker::Cook({}, Empty, F.Runner()).bSuccess);
	F.Request.Mode = ECook::None;
	TestFalse(TEXT("None 不得带包"), F.Cook().bSuccess);
	TestEqual(TEXT("前置拒绝和 UFS 均不调工具"), F.Calls, 0);
	F.Request.Mode = ECook::Incremental;
	auto R = F.Cook();
	TestTrue(TEXT("增量参数只发送明确目标"), R.bSuccess && F.Command.Arguments.Contains(TEXT("-targetplatform=Windows"))
		&& F.Command.Arguments.Contains(TEXT("-PACKAGE=")) && F.Command.Arguments.Contains(TEXT("/Game/Test/英雄"))
		&& F.Command.Arguments.Contains(TEXT("/Game/Maps/Start")) && F.Command.Arguments.Contains(TEXT("-cooksinglepackage"))
		&& !F.Command.Arguments.Contains(TEXT("-OutputDir=")));
	TestTrue(TEXT("引号保护中文、空格和 shell 元字符"), F.Command.Arguments.StartsWith(TEXT("\"") + F.Env.ProjectFile + TEXT("\" ")));
	TestTrue(TEXT("记录本次输出、耗时和脱敏摘要"), R.Tool.OutputDirectory.EndsWith(TEXT("Saved/Cooked/Windows"))
		&& R.Tool.Duration >= FTimespan::Zero() && !R.Tool.Log.IsEmpty()
		&& !R.Tool.Log.Contains(TEXT("DO_NOT_LOG")) && !R.Tool.Log.Contains(F.Env.ProjectFile));
	F.Request.Mode = ECook::Full;
	F.IoStore();
	R = F.Cook();
	TestTrue(TEXT("显式 Full；单独的 IoStore 设置"), R.bSuccess && !F.Command.Arguments.Contains(TEXT("-PACKAGE="))
		&& !F.Command.Arguments.Contains(TEXT("-cooksinglepackage"))
		&& F.Command.Arguments.Contains(TEXT("-OutputDir=\"") + R.Tool.OutputDirectory + TEXT("\""))
		&& R.Tool.OutputDirectory.EndsWith(TEXT("Saved/HotUpdateBuild/IoStoreCook/Windows"))
		&& F.Command.Arguments.Contains(TEXT("bUseIoStore=True")) && F.Command.Arguments.Contains(TEXT("bUseZenStore=False"))
		&& F.Command.Arguments.Contains(TEXT("bShareMaterialShaderCode=False")));
	TestEqual(TEXT("全量、增量各一次"), F.Calls, 2);
	F.Request.Mode = ECook::Skip;
	TestTrue(TEXT("Full 亦可由 Skip 核对"), F.Cook().bSuccess);
	TestEqual(TEXT("Skip 未执行"), F.Calls, 2);
	F.Request.Mode = ECook::Incremental;
	F.Request.Packages[0].Key += TEXT("+/Game/NotSelected");
	TestFalse(TEXT("不能在包名中插入额外目标"), F.Cook().bSuccess);
	F.Env.ProjectFile += TEXT("\" -other=\"project.uproject");
	TestFalse(TEXT("拒绝带引号的请求"), FHotUpdateCooker::CompileProject(F.Env, EPlatform::Windows, F.Runner()).Succeeded());
	TestEqual(TEXT("参数错误不调工具"), F.Calls, 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateCookPlatformsTest, "HotUpdate.Core.Cooker.PlatformArguments",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateCookPlatformsTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateCookerTests;
	FFixture F;
	if (!TestTrue(TEXT("独立工程"), F.Init())) return false;
	const auto Products = F.Products;
	const struct
	{
		EPlatform Platform;
		ETexture Texture;
		const TCHAR* Build;
		const TCHAR* Cook;
	} Targets[] = {
		{ EPlatform::Windows, ETexture::Multi, TEXT("Win64"), TEXT("Windows") },
		{ EPlatform::Android, ETexture::Multi, TEXT("Android"), TEXT("Android") },
		{ EPlatform::Android, ETexture::ASTC, TEXT("Android"), TEXT("Android_ASTC") },
		{ EPlatform::Android, ETexture::ETC2, TEXT("Android"), TEXT("Android_ETC2") },
		{ EPlatform::Android, ETexture::DXT, TEXT("Android"), TEXT("Android_DXT") },
		{ EPlatform::IOS, ETexture::Multi, TEXT("IOS"), TEXT("IOS") },
		{ EPlatform::Linux, ETexture::Multi, TEXT("Linux"), TEXT("Linux") },
	};
	for (const auto& Target : Targets)
	{
		F.Products.Reset();
		const auto Compile = FHotUpdateCooker::CompileProject(F.Env, Target.Platform, F.Runner());
		TestTrue(TEXT("UBT 不经 shell，使用真实项目名、目标和引号"), Compile.Succeeded()
			&& !F.Command.Executable.EndsWith(TEXT("cmd.exe"))
			&& F.Command.Arguments.Contains(TEXT("\"") + F.Env.EngineDir / TEXT("Binaries/DotNET/UnrealBuildTool/UnrealBuildTool.dll\""))
			&& F.Command.Arguments.Contains(FString::Printf(TEXT("\"Sample\" %s Development -project=\"%s\""), Target.Build, *F.Env.ProjectFile))
			&& Compile.OutputDirectory.EndsWith(FString(TEXT("/Binaries/")) + Target.Build));
		F.Products = Products;
		F.Request.Platform = Target.Platform;
		F.Request.TextureFormat = Target.Texture;
		const auto Result = F.Cook();
		TestTrue(TEXT("Cook 目标和输出目录匹配"), Result.bSuccess
			&& F.Command.Arguments.Contains(FString::Printf(TEXT("-targetplatform=%s "), Target.Cook))
			&& Result.Tool.OutputDirectory.EndsWith(FString(TEXT("/Cooked/")) + Target.Cook));
	}
	F.Request.Platform = static_cast<EPlatform>(-1);
	TestFalse(TEXT("未知平台不回退 Windows"), F.Cook().bSuccess);
	TestEqual(TEXT("七组编译、Cook 各一次"), F.Calls, 14);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateCookSidecarsTest, "HotUpdate.Core.Cooker.RequiredAndObservedSidecars",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateCookSidecarsTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateCookerTests;
	const TCHAR* Suffixes[] = { TEXT(".uexp"), TEXT(".ubulk"), TEXT(".m.ubulk"), TEXT(".ubulk2"), TEXT(".uptnl") };
	for (const auto* Suffix : Suffixes)
	{
		FFixture Missing;
		if (!TestTrue(TEXT("独立工程"), Missing.Init())) return false;
		const FString Required = Missing.Request.Packages[0].Key + Suffix;
		Missing.Request.RequiredCookOutputs.Add(Required);
		const auto Result = Missing.Cook();
		TestTrue(TEXT("每种必需伴随文件缺失都阻断"), !Result.bSuccess && Has(Result, TEXT("MissingCookOutput"), Required));
		TestFalse(TEXT("失败没有缓存"), FPaths::FileExists(Missing.Cache()));
	}
	FFixture F;
	if (!TestTrue(TEXT("独立工程"), F.Init())) return false;
	for (const auto* Suffix : Suffixes) F.Products.Add(FString(TEXT("Content/Test/英雄")) + Suffix);
	auto R = F.Cook();
	TestTrue(TEXT("所有实际产生的伴随入记录，不要求地图也有"), R.bSuccess && R.Files.Num() == 7
		&& R.Checks.VerifiedCookOutputs.Num() == 2 && !R.Checks.bOutputVerified);
	TestTrue(TEXT("非 Skip 也能进行只读提交前核验"), FHotUpdateCooker::ValidateCookOutputs(F.Env, F.Request).bSuccess);
	F.Request.Mode = ECook::Skip;
	TestTrue(TEXT("移除本轮独立夹具中的复合后缀旁文件"), IFileManager::Get().Delete(*F.Path(TEXT("Content/Test/英雄.m.ubulk"))));
	R = F.Cook();
	TestTrue(TEXT("缓存确认过的旁文件缺失，不降级为可选"), !R.bSuccess
		&& Has(R, TEXT("MissingCookOutput"), TEXT("/Game/Test/英雄.m.ubulk")));
	TestEqual(TEXT("两次核验都不启动 Cook"), F.Calls, 1);
	F.Products.Remove(TEXT("Content/Test/英雄.m.ubulk"));
	F.Request.Mode = ECook::Incremental;
	R = F.Cook();
	TestTrue(TEXT("相同输入重新 Cook 也不能丢失已知伴随"), !R.bSuccess
		&& Has(R, TEXT("MissingCookOutput"), TEXT("/Game/Test/英雄.m.ubulk")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateCookMetadataTest, "HotUpdate.Core.Cooker.IoStoreMetadata",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateCookMetadataTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateCookerTests;
	for (const TCHAR* Name : { TEXT("packagestore.manifest"), TEXT("scriptobjects.bin") })
	{
		FFixture F;
		if (!TestTrue(TEXT("独立工程"), F.Init())) return false;
		F.IoStore();
		F.Products.Remove(FString(TEXT("Metadata/")) + Name);
		const auto R = F.Cook();
		TestTrue(TEXT("IoStore 元数据缺任一即失败"), !R.bSuccess && Has(R, TEXT("MissingCookOutput"), Name));
		TestEqual(TEXT("不自动降级到 Pak 或重试"), F.Calls, 1);
	}
	FFixture F;
	if (!TestTrue(TEXT("独立工程"), F.Init())) return false;
	F.IoStore();
	TestTrue(TEXT("两份元数据完整"), F.Cook().bSuccess);
	F.Request.Mode = ECook::Skip;
	TestTrue(TEXT("合法缓存"), F.Cook().bSuccess);
	TestTrue(TEXT("同长度替换元数据"), F.Save(F.Path(TEXT("Metadata/packagestore.manifest")), TEXT("forged")));
	TestFalse(TEXT("元数据内容不符阻断"), F.Cook().bSuccess);
	TestEqual(TEXT("Skip 无工具调用"), F.Calls, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateCookCacheInputsTest, "HotUpdate.Core.Cooker.CacheProvenance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateCookCacheInputsTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateCookerTests;
	FFixture F;
	if (!TestTrue(TEXT("独立工程"), F.Init())) return false;
	F.Request.CookInputDigest = FString::ChrN(40, TEXT('a'));
	const auto R = F.Cook();
	if (!TestTrue(TEXT("生成可读记录"), R.bSuccess && FPaths::FileExists(F.Cache()))) return false;
	FString Record;
	TestTrue(TEXT("缓存包含源、依赖摘要和相对产物，不记本机路径"), FFileHelper::LoadFileToString(Record, *F.Cache())
		&& Record.Contains(TEXT("sourcesAndDependenciesDigest")) && Record.Contains(TEXT("/Game/Test/英雄"))
		&& Record.Contains(TEXT("Sample/Content/Test/英雄.uasset")) && !Record.Contains(F.Temp.GetPath()));
	F.Request.Mode = ECook::Skip;
	auto Check = F.Cook();
	TestTrue(TEXT("来源与输出重验后才交付证据"), Check.bSuccess && !Check.Tool.bLaunched
		&& Check.Checks.CookInputDigest == F.Request.CookInputDigest && Check.Files.Num() == 2);
	const auto Original = F.Request;
	for (const auto Other : { EPlatform::Linux, EPlatform::IOS })
	{
		F.Request.Platform = Other;
		// 连同产物和记录一起复制到另一平台，不能只按目录存在性通过。
		const FHotUpdateBuildPaths Paths(FPaths::GetPath(F.Env.ProjectFile) / TEXT("Saved"));
		const FString Directory = Paths.GetCookedPlatformDir(Other);
		for (const auto& File : R.Files) TestTrue(TEXT("模拟相同内容"), F.Save(Directory / File.RelativePath, TEXT("cooked")));
		TestTrue(TEXT("复制旧记录"), F.Save(F.Cache(), Record));
		Check = F.Cook();
		TestTrue(TEXT("跨平台拒绝"), !Check.bSuccess && Has(Check, TEXT("CookInputMismatch")));
	}
	F.Request = Original;
	F.Request.Format = EFormat::IoStore;
	TestFalse(TEXT("拒绝跨格式"), F.Cook().bSuccess);
	F.Request = Original;
	F.Request.TextureFormat = ETexture::ASTC;
	TestFalse(TEXT("拒绝纹理设置变化"), F.Cook().bSuccess);
	F.Request = Original;
	F.Env.EngineVersion += TEXT("-other");
	TestFalse(TEXT("拒绝引擎变化"), F.Cook().bSuccess);
	F.Env.EngineVersion = TEXT("5.9.0");
	F.Env.BuildOptionsDigest += TEXT("x");
	TestFalse(TEXT("拒绝有效选项变化"), F.Cook().bSuccess);
	F.Env.BuildOptionsDigest = TEXT("cook-options");
	F.Request.CookInputDigest = FString::ChrN(40, TEXT('b'));
	TestFalse(TEXT("拒绝计划来源摘要变化"), F.Cook().bSuccess);
	F.Request = Original;
	F.Request.Packages[0].DirectDependencies[0].Relation = EHotUpdateSourceRelation::Soft;
	TestFalse(TEXT("关系变化，即使提交了相同摘要也失败"), F.Cook().bSuccess);
	F.Request = Original;
	const FString Config = FPaths::GetPath(F.Env.ProjectFile) / TEXT("Config/DefaultGame.ini");
	TestTrue(TEXT("更改有效配置"), F.Save(Config, TEXT("option=1")));
	TestFalse(TEXT("拒绝配置变化"), F.Cook().bSuccess);
	TestTrue(TEXT("恢复配置"), F.Save(Config, TEXT("option=0")));
	TestTrue(TEXT("缓存没有被失败的 Skip 覆写"), F.Cook().bSuccess);
	TestTrue(TEXT("同长度更改依赖源"), F.Save(F.Request.Packages[1].LocalSourcePath, TEXT("MAP")));
	TestFalse(TEXT("拒绝旧依赖"), F.Cook().bSuccess);
	TestTrue(TEXT("恢复源"), F.Save(F.Request.Packages[1].LocalSourcePath, TEXT("map")));
	TestTrue(TEXT("同长度替换已记录输出"), F.Save(F.Path(F.Products[0]), TEXT("forged")));
	Check = F.Cook();
	TestTrue(TEXT("不信任旧文件名和大小"), !Check.bSuccess && Has(Check, TEXT("CookOutputMismatch"))
		&& Check.Checks.VerifiedCookOutputs.IsEmpty() && Check.Files.IsEmpty());
	TestEqual(TEXT("仅首次调用"), F.Calls, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateCookCacheRepairTest, "HotUpdate.Core.Cooker.CacheRepairAndFailure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateCookCacheRepairTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateCookerTests;
	FFixture F;
	if (!TestTrue(TEXT("独立工程"), F.Init())) return false;
	if (!TestTrue(TEXT("新建记录"), F.Cook().bSuccess)) return false;
	FString Record;
	if (!TestTrue(TEXT("读取 UTF-8 记录"), FFileHelper::LoadFileToString(Record, *F.Cache()))) return false;
	F.Request.Mode = ECook::Skip;
	TestTrue(TEXT("模拟无来源旧目录"), IFileManager::Get().Delete(*F.Cache()));
	const auto Old = F.Cook();
	TestTrue(TEXT("旧文件不可自动迁移"), !Old.bSuccess && Has(Old, TEXT("CookCacheUnknown")));
	TestTrue(TEXT("模拟损坏记录"), F.Save(F.Cache(), TEXT("{\"schema\":1")));
	TestFalse(TEXT("损坏记录拒绝 Skip"), F.Cook().bSuccess);
	const FString Fake = Record.Replace(TEXT("\"outputs\":["), TEXT("\"outputs\":[{\"key\":\"/Game/Test/英雄.uexp\"},"));
	TestTrue(TEXT("保留 inputDigest，插入伪伴随"), Fake != Record && F.Save(F.Cache(), Fake));
	TestFalse(TEXT("拒绝损坏输出记录"), F.Cook().bSuccess);
	F.Request.Mode = ECook::Incremental;
	TestTrue(TEXT("完整重新 Cook 可以修复无效记录"), F.Cook().bSuccess);
	F.Request.Mode = ECook::Skip;
	TestTrue(TEXT("修复后完整读回"), F.Cook().bSuccess);
	TestEqual(TEXT("仅创建和重建调用工具"), F.Calls, 2);

	FFixture Blocked;
	if (!TestTrue(TEXT("独立工程"), Blocked.Init())) return false;
	TestTrue(TEXT("同名目录阻止缓存替换"), IFileManager::Get().MakeDirectory(*Blocked.Cache(), true));
	auto Result = Blocked.Cook();
	TestTrue(TEXT("退出 0 但缓存未可靠写回，不交付证明"), !Result.bSuccess && Result.Tool.Succeeded()
		&& Has(Result, TEXT("CookCacheWriteFailed")) && Result.Checks.CookInputDigest.IsEmpty());
	TestTrue(TEXT("保留已有目录"), FPaths::DirectoryExists(Blocked.Cache()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateCookCancelTest, "HotUpdate.Core.Cooker.CancelAndSourceRace",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateCookCancelTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateCookerTests;
	FFixture F;
	if (!TestTrue(TEXT("独立工程"), F.Init())) return false;
	bool bCancel = true;
	FHotUpdateSnapshotControl Control;
	Control.IsCancelled = [&] { return bCancel; };
	TestFalse(TEXT("启动前取消"), FHotUpdateCooker::Cook(F.Env, F.Request, F.Runner(), Control).bSuccess);
	TestEqual(TEXT("未启动"), F.Calls, 0);
	bCancel = false;
	F.DuringRun = [&] { bCancel = true; };
	auto Result = FHotUpdateCooker::Cook(F.Env, F.Request, F.Runner(), Control);
	TestTrue(TEXT("执行中取消，返回进程退出状态但不提交缓存"), Result.Tool.Succeeded() && !Result.bSuccess
		&& Has(Result, TEXT("Cancelled")) && !FPaths::FileExists(F.Cache()));
	TestTrue(TEXT("保留产物现场"), FPaths::FileExists(F.Path(F.Products[0])));
	F.DuringRun = [&] { F.Save(F.Request.Packages[0].LocalSourcePath, TEXT("edited")); };
	Result = F.Cook();
	TestTrue(TEXT("执行期间修改源文件阻断"), Result.Tool.Succeeded() && !Result.bSuccess
		&& Has(Result, TEXT("CookInputMismatch")) && !FPaths::FileExists(F.Cache()));
	TestEqual(TEXT("执行取消和源变化各一次"), F.Calls, 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateCookPlanTest, "HotUpdate.Core.Cooker.PlanProjectionAndSkip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateCookPlanTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateCookerTests;
	using namespace HotUpdatePlanning;
	auto In = HotUpdatePatchAnalysisTests::Sample();
	const auto Order = [](const auto& A, const auto& B) { return A.Key.Compare(B.Key, ESearchCase::CaseSensitive) < 0; };
	// 合成夹具按示例顺序构造，实际 02 采集器交付的是按键排序的规范序列。
	In.Current.Entries.Sort(Order);
	FFixture F;
	if (!TestTrue(TEXT("独立工程"), F.Init())) return false;
	F.Products.Reset();
	F.IoStore();
	const FString Root = FPaths::GetPath(F.Env.ProjectFile);
	for (auto& Entry : In.Current.Entries)
	{
		const bool bUFS = Entry.Kind == EHotUpdateSourceKind::UFS;
		FString Path = TEXT("Content/") + Entry.Key.RightChop(6);
		if (!bUFS) Path += Entry.Key == HotUpdatePatchAnalysisTests::Map ? TEXT(".umap") : TEXT(".uasset");
		Entry.LocalSourcePath = Root / Path;
		if (!TestTrue(TEXT("写入测试源"), F.Save(Entry.LocalSourcePath, Entry.SourceHash))) return false;
		if (!bUFS && Entry.Key != HotUpdatePatchAnalysisTests::Map) F.Products.Add(Path);
	}
	HotUpdateSnapshot::FSourceFileReader Reader;
	if (!TestTrue(TEXT("取真实源摘要"), Reader.ReadFiles(In.Current, {}))) return false;
	for (auto& Entry : In.Baseline.Source.Snapshot.Entries)
	{
		if (Entry.Key == HotUpdatePatchAnalysisTests::Hero) continue;
		const auto* Current = In.Current.Entries.FindByPredicate([&](const auto& Item) { return Item.Key == Entry.Key; });
		if (!Current) return false;
		Entry.SourceHash = Current->SourceHash;
		Entry.SourceBytes = Current->SourceBytes;
	}
	HotUpdatePatchAnalysisTests::RebuildGraph(In);
	In.Evidence.RequiredSidecars.Add(HotUpdatePatchAnalysisTests::Hero, { TEXT(".ubulk2") });
	F.Products.Add(TEXT("Content/Test/Hero.ubulk2"));
	F.Products.Add(TEXT("Content/Test/Body.uexp"));
	const auto Analyze = [&] { return AnalyzePatch(In.Request, In.Baseline, In.Current, In.Graph, In.Evidence); };
	const auto Incremental = Analyze();
	if (!TestTrue(TEXT("真实计划投影到冻结的 Cook 请求"),
		FHotUpdateCookRequest::FromPatch(Incremental, In.Current, F.Request))) return false;
	TestTrue(TEXT("两项入包，三项参 Cook"), Incremental.PackagesToPack.Num() == 2 && F.Request.Packages.Num() == 3);
	const auto R = F.Cook();
	TestTrue(TEXT("只向计划回传已核实的必需项，可选旁文件另行记录"), R.bSuccess && R.Files.Num() == 7
		&& R.Checks.VerifiedCookOutputs.Num() == Incremental.RequiredCookOutputs.Num()
		&& !R.Checks.VerifiedCookOutputs.Contains(TEXT("/Game/Test/Body.uexp")));
	for (const auto& Key : Incremental.RequiredCookOutputs) TestTrue(Key, R.Checks.VerifiedCookOutputs.Contains(Key));
	for (const auto Mode : { EHotUpdateCookMode::Full, EHotUpdateCookMode::Skip })
	{
		In.Request.CookMode = Mode;
		const auto Plan = Analyze();
		TestTrue(TEXT("Full/Skip 从必要主文件恢复覆盖集合"), Plan.PackagesToCook.IsEmpty()
			&& FHotUpdateCookRequest::FromPatch(Plan, In.Current, F.Request) && F.Request.Packages.Num() == 3
			&& F.Request.CookInputDigest == R.Checks.CookInputDigest);
	}
	TestTrue(TEXT("Skip 复用合法增量缓存"), F.Cook().bSuccess);
	TestTrue(TEXT("移除未入包依赖的已知旁文件"), IFileManager::Get().Delete(*F.Path(TEXT("Content/Test/Body.uexp"))));
	const auto Missing = F.Cook();
	TestTrue(TEXT("Skip 不可仅核对入包的两项"), !Missing.bSuccess && Has(Missing, TEXT("MissingCookOutput"), TEXT("/Game/Test/Body.uexp")));
	auto Damaged = Incremental;
	Damaged.PackagesToCook.Reset();
	TestFalse(TEXT("原计划被改写，不能成为全量调用"), FHotUpdateCookRequest::FromPatch(Damaged, In.Current, F.Request));
	In.Current.TextureFormat = ETexture::ASTC;
	TestFalse(TEXT("不把另一份快照绑定到旧计划"), FHotUpdateCookRequest::FromPatch(Incremental, In.Current, F.Request));

	In = HotUpdatePatchAnalysisTests::Sample(1, 2);
	In.Current.Entries.Sort(Order);
	const auto UfsOnly = Analyze();
	TestTrue(TEXT("链式第二个补丁只有 UFS"), FHotUpdateCookRequest::FromPatch(UfsOnly, In.Current, F.Request)
		&& F.Request.Mode == ECook::None && F.Request.Packages.IsEmpty() && F.Cook().bSuccess);
	TestEqual(TEXT("整个序列只有第一次增量启动工具"), F.Calls, 1);
	return true;
}

#endif
