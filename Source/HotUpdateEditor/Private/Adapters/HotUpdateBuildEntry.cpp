// Copyright czm. All Rights Reserved.

#include "Adapters/HotUpdateBuildEntry.h"
#include "HotUpdateCustomPackageBuilder.h"
#include "HotUpdateEditor.h"
#include "HotUpdatePatchPackageBuilder.h"

bool FHotUpdateBuildEntry::UsePipeline() const
{
	check(IsInGameThread());
#if WITH_DEV_AUTOMATION_TESTS
	if (Injection.IsSet()) return true;
#endif
	UE_LOG(LogHotUpdateEditor, Log, TEXT("BuildRoute=Legacy RunId=%s"), *FGuid::NewGuid().ToString());
	return false;
}

#if WITH_DEV_AUTOMATION_TESTS
void FHotUpdateBuildEntry::Record(FGuid Id) const
{
	const FString Line = FString::Printf(TEXT("BuildRoute=Pipeline RunId=%s"), *Id.ToString());
	if (Injection->Log) Injection->Log(Line);
	else UE_LOG(LogHotUpdateEditor, Log, TEXT("%s"), *Line);
}

FHotUpdateBuildOutcome FHotUpdateBuildEntry::MissingOwner(EHotUpdateBuildKind Kind) const
{
	FHotUpdateBuildOutcome Rejected;
	Rejected.RunId = FGuid::NewGuid();
	Rejected.Kind = Kind;
	Rejected.Diagnostics.Add({ TEXT("MissingOwner"), EHotUpdateDiagnosticSeverity::Error, TEXT("BuildEntry"), {},
		TEXT("异步构建需要共享的构建器"), TEXT("请使用同步入口或共享指针。") });
	Record(Rejected.RunId);
	return Rejected;
}

FHotUpdateBuildOutcome FHotUpdateBuildEntry::Run(EHotUpdateBuildKind Kind,
	const HotUpdateBuildAdapter::FConversion& Input, TFunction<void(const FHotUpdateBuildOutcome&)> AsyncComplete)
{
	if (Input.HasError() || (Service && !Service->IsIdle()))
	{
		FHotUpdateBuildOutcome Rejected;
		Rejected.RunId = FGuid::NewGuid();
		Rejected.Kind = Kind;
		Rejected.Diagnostics.Add(Input.HasError() ? Input.GetError() : FHotUpdateDiagnostic{
			TEXT("Busy"), EHotUpdateDiagnosticSeverity::Error, TEXT("BuildEntry"), {}, TEXT("已有构建任务正在进行中"), {} });
		Record(Rejected.RunId);
		if (AsyncComplete) AsyncComplete(Rejected);
		return Rejected;
	}

	const auto& Request = *Input.GetValue().Request;
	constexpr auto Mode = EHotUpdateRunMode::InMemoryTest;
	if (!AsyncComplete)
	{
		FHotUpdateBuildPipeline Pipeline(Request, Injection->Tool, Mode, { Injection->Execute, Injection->Progress, {} });
		Record(Pipeline.GetRunId());
		return Pipeline.Run();
	}
	if (!Service) Service = MakeUnique<FHotUpdateBuildService>();
	Subscription = MakeShared<FHotUpdateBuildSubscription>();
	Subscription->OnComplete = MoveTemp(AsyncComplete);
	Subscription->OnProgress = Injection->Progress;
	const auto Handle = Service->Start(Request, Injection->Tool, Mode, Injection->Execute, Subscription);
	Record(Handle->RunId);
	return {};
}
#endif

void FHotUpdateBuildEntry::Base(FHotUpdateBaseVersionBuilder& Builder, const FHotUpdateBaseVersionBuildConfig& Config)
{
	if (!UsePipeline()) return Builder.BuildBaseVersion(Config);
#if WITH_DEV_AUTOMATION_TESTS
	using namespace HotUpdateBuildAdapter;
	const auto Input = FromBase(Config, {});
	if (Config.bSynchronousMode)
	{
		Builder.OnBuildComplete.Broadcast(ToBaseResult(Run(EHotUpdateBuildKind::Base, Input)));
		return;
	}
	if (!Builder.DoesSharedInstanceExist())
	{
		const auto Error = ToBaseResult(MissingOwner(EHotUpdateBuildKind::Base));
		Builder.OnBuildComplete.Broadcast(Error);
		return;
	}
	Run(EHotUpdateBuildKind::Base, Input, [Weak = Builder.AsWeak()](const FHotUpdateBuildOutcome& Outcome)
	{
		if (auto Target = Weak.Pin()) Target->OnBuildComplete.Broadcast(ToBaseResult(Outcome));
	});
#endif
}

FHotUpdatePatchPackageResult FHotUpdateBuildEntry::Patch(FHotUpdatePatchPackageBuilder& Builder,
	const FHotUpdatePatchPackageConfig& Config, EHotUpdateAndroidTextureFormat Texture)
{
	if (!UsePipeline())
	{
		if (Config.bSynchronousMode) return Builder.BuildPatchPackage(Config);
		Builder.BuildPatchPackageAsync(Config);
		return {};
	}
#if WITH_DEV_AUTOMATION_TESTS
	using namespace HotUpdateBuildAdapter;
	const auto Input = FromPatch(Config, Texture, {});
	if (Config.bSynchronousMode) return ToPatchResult(Run(EHotUpdateBuildKind::Patch, Input));
	if (!Builder.DoesSharedInstanceExist())
	{
		const auto Error = ToPatchResult(MissingOwner(EHotUpdateBuildKind::Patch));
		Builder.OnComplete.Broadcast(Error);
		return Error;
	}
	Run(EHotUpdateBuildKind::Patch, Input, [Weak = Builder.AsWeak()](const FHotUpdateBuildOutcome& Outcome)
	{
		if (auto Target = Weak.Pin()) Target->OnComplete.Broadcast(ToPatchResult(Outcome));
	});
#endif
	return {};
}

void FHotUpdateBuildEntry::Custom(FHotUpdateCustomPackageBuilder& Builder, const FHotUpdateCustomPackageConfig& Config)
{
	if (!UsePipeline()) return Builder.BuildCustomPackageAsync(Config);
#if WITH_DEV_AUTOMATION_TESTS
	using namespace HotUpdateBuildAdapter;
	if (!Builder.DoesSharedInstanceExist())
	{
		const auto Error = ToCustomResult(MissingOwner(EHotUpdateBuildKind::Custom));
		Builder.OnComplete.Broadcast(Error);
		return;
	}
	Run(EHotUpdateBuildKind::Custom, FromCustom(Config), [Weak = Builder.AsWeak()](const FHotUpdateBuildOutcome& Outcome)
	{
		if (auto Target = Weak.Pin()) Target->OnComplete.Broadcast(ToCustomResult(Outcome));
	});
#endif
}
