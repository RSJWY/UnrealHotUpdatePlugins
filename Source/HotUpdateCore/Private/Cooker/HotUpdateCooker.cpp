// Copyright czm. All Rights Reserved.

#include "Cooker/HotUpdateCooker.h"
#include "Assets/SourcePaths.h"
#include "Cooker/HotUpdateCookExtensions.h"
#include "Cooker/HotUpdateCookerInternal.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "Misc/PathViews.h"
#include "Planning/PatchPlanDigest.h"
#include "Snapshot/SourceFileReader.h"

namespace HotUpdateCook
{
	bool Error(FHotUpdateCookResult& Out, FName Code, const FString& Key, const FString& Message)
	{
		Out.Diagnostics.Add({ Code, EHotUpdateDiagnosticSeverity::Error, TEXT("Cook"), Key, Message,
			TEXT("核对目标、平台及资产格式；关闭跳过 Cook，重新执行全量或增量 Cook。") });
		return false;
	}

	// 只认冻结源文件对应的项目/引擎沙盒位置。不查当前挂载表，也不全盘搜索同名包。
	static bool ResolvePackage(const FHotUpdateCookEnvironment& Env, const FHotUpdateSourceEntry& Package,
		FString& Relative)
	{
		FString Key = Package.Key;
		if (Package.Kind != EHotUpdateSourceKind::Package || !HotUpdateSnapshot::NormalizePackage(Key)
			|| Key.Contains(TEXT("+")) || !Key.Equals(Package.Key, ESearchCase::CaseSensitive)) return false;
		FString File = Package.LocalSourcePath;
		FPaths::NormalizeFilename(File);
		const FString Extension = FPaths::GetExtension(File, true).ToLower();
		if ((Extension != TEXT(".uasset") && Extension != TEXT(".umap")) || FPaths::IsRelative(File)
			|| File.Contains(TEXT("/../")) || File.Contains(TEXT("/./")) || File.Contains(TEXT("\""))) return false;

		const int32 Split = Key.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 1);
		const FString Mount = Key.Left(Split);
		const FString Content = TEXT("Content") + Key.Mid(Split) + Extension;
		const FString ProjectDir = FPaths::GetPath(Env.ProjectFile);
		FStringView Child;
		const bool bProject = FPathViews::TryMakeChildPathRelativeTo(File, ProjectDir, Child);
		if (!bProject && !FPathViews::TryMakeChildPathRelativeTo(File, Env.EngineDir, Child)) return false;
		const FString Local(Child);
		if (Mount == TEXT("/Game") || Mount == TEXT("/Engine"))
		{
			if (bProject != (Mount == TEXT("/Game")) || Local != Content) return false;
		}
		else if (!Local.StartsWith(TEXT("Plugins/")) || !Local.EndsWith(Mount / Content)) return false;
		const FString Root = bProject ? FPaths::GetBaseFilename(Env.ProjectFile) : FString(TEXT("Engine"));
		Relative = Root / Local;
		return true;
	}

	struct FLayout
	{
		TArray<FHotUpdateCookFile> Candidates;
		TSet<FString> Required;
		TMap<FString, int64> Before;

		bool Resolve(const FHotUpdateCookEnvironment& Env, const FHotUpdateCookRequest& Request,
			bool bLegacyFull, FHotUpdateCookResult& Out)
		{
			if (!ValidEnvironment(Env) || !ValidTarget(Request.Platform, Request.TextureFormat, Request.Format)
				|| Request.Mode < ECook::Full || Request.Mode > ECook::Skip
				|| (Request.Packages.IsEmpty() && !bLegacyFull))
			{
				return Error(Out, TEXT("InvalidCookRequest"), TEXT("Request"), TEXT("缺少合法的 Cook 模式、项目、平台或目标包。"));
			}
			const FHotUpdateBuildPaths Paths(FPaths::GetPath(Env.ProjectFile) / TEXT("Saved"));
			Out.Tool.OutputDirectory = FHotUpdateCooker::GetPatchCookedPlatformDir(Paths, Request.Platform,
				Request.TextureFormat, Request.Format);

			TSet<FString> All;
			const auto Add = [&](const FString& Key, const FString& Path, bool bRequired)
			{
				Candidates.Add({ Key, Path, 0, {} });
				All.Add(Key);
				if (bRequired) Required.Add(Key);
			};
			TSet<FString> Packages;
			for (const auto& Entry : Request.Packages)
			{
				FString Relative;
				if (Packages.Contains(Entry.Key) || !ResolvePackage(Env, Entry, Relative))
				{
					return Error(Out, TEXT("InvalidCookPackage"), Entry.Key, TEXT("包名、源文件或沙盒位置无效，或目标重复。"));
				}
				Packages.Add(Entry.Key);
				Add(Entry.Key + FPaths::GetExtension(Relative, true).ToLower(), Relative, true);
				const FString Stem = FPaths::GetBaseFilename(Relative, false);
				for (const TCHAR* Suffix : SidecarExtensions)
				{
					Add(Entry.Key + Suffix, Stem + Suffix, false);
				}
			}
			const FString Project = FPaths::GetBaseFilename(Env.ProjectFile);
			if (bLegacyFull)
			{
				// 旧补丁在 Diff 前无可核对的目标列表；至少确认全量 Cook 产生了本项目的新注册表。
				Add(TEXT("AssetRegistry.bin"), Project / TEXT("AssetRegistry.bin"), true);
			}
			if (Request.Format == EFormat::IoStore)
			{
				for (const TCHAR* Name : { TEXT("packagestore.manifest"), TEXT("scriptobjects.bin") })
				{
					Add(Name, Project / TEXT("Metadata") / Name, true);
				}
			}
			for (const auto& Key : Request.RequiredCookOutputs)
			{
				const FString* Actual = All.Find(Key);
				if (!Actual || !Actual->Equals(Key, ESearchCase::CaseSensitive))
					return Error(Out, TEXT("InvalidCookOutput"), Key, TEXT("计划要求的 Cook 产物与目标包或格式不符。"));
				Required.Add(Key);
			}
			Candidates.Sort([](const auto& A, const auto& B) { return A.Key.Compare(B.Key, ESearchCase::CaseSensitive) < 0; });
			return true;
		}

		bool Capture(const FHotUpdateSnapshotControl& Control, FHotUpdateCookResult& Out)
		{
			for (const auto& File : Candidates)
			{
				if (Control.Cancelled()) return Error(Out, TEXT("Cancelled"), TEXT("Cook"), TEXT("Cook 启动前已取消。"));
				const FString Path = Out.Tool.OutputDirectory / File.RelativePath;
				if (!FPaths::FileExists(Path)) continue;
				int64 Time;
				if (!GetWriteTime(Path, Time))
					return Error(Out, TEXT("InvalidCookOutput"), File.Key, TEXT("无法核对旧产物的文件状态。"));
				Before.Add(File.Key, Time);
			}
			return true;
		}

		bool Inspect(const FHotUpdateSnapshotControl& Control, FHotUpdateCookResult& Out) const
		{
			FHotUpdateSourceSnapshot Disk;
			TArray<FHotUpdateCookFile> Files;
			for (const auto& File : Candidates)
			{
				const FString Path = Out.Tool.OutputDirectory / File.RelativePath;
				const auto Stat = IFileManager::Get().GetStatData(*Path);
				if (!Stat.bIsValid)
				{
					if (Required.Contains(File.Key))
						Error(Out, TEXT("MissingCookOutput"), File.Key, TEXT("缺少必要的 Cook 文件。"));
					continue;
				}
				if (Stat.bIsDirectory || Stat.FileSize <= 0)
				{
					Error(Out, TEXT("InvalidCookOutput"), File.Key, TEXT("Cook 产物不是非空文件。"));
					continue;
				}
				if (File.Key.EndsWith(TEXT(".uasset")) || File.Key.EndsWith(TEXT(".umap")))
				{
					const FString Other = FPaths::ChangeExtension(Path, File.Key.EndsWith(TEXT(".uasset")) ? TEXT("umap") : TEXT("uasset"));
					if (FPaths::FileExists(Other))
						Error(Out, TEXT("AmbiguousCookOutput"), File.Key, TEXT("同一包同时存在地图和资产文件。"));
				}
				int64 Time;
				if (!GetWriteTime(Path, Time))
				{
					Error(Out, TEXT("InvalidCookOutput"), File.Key, TEXT("无法核对 Cook 产物的文件状态。"));
					continue;
				}
				if (const auto* Old = Before.Find(File.Key); Old && *Old == Time)
				{
					Error(Out, TEXT("StaleCookOutput"), File.Key, TEXT("本次 Cook 未重新生成旧文件，不能确认其来源。"));
				}
				auto& Entry = Disk.Entries.AddDefaulted_GetRef();
				Entry.Key = File.Key;
				Entry.LocalSourcePath = Path;
				Files.Add_GetRef(File).WriteTime = Time;
			}
			// 工具失败也先枚举完缺失项，但不读回/发布任何部分证据。
			if (!Out.Diagnostics.IsEmpty()) return false;
			HotUpdateSnapshot::FSourceFileReader Reader;
			if (!Reader.ReadFiles(Disk, Control))
			{
				Out.Diagnostics.Append(MoveTemp(Disk.Diagnostics));
				return false;
			}
			for (int32 Index = 0; Index < Files.Num(); ++Index)
			{
				Files[Index].Size = Disk.Entries[Index].SourceBytes;
				Files[Index].Hash = MoveTemp(Disk.Entries[Index].SourceHash);
				int64 Time;
				if (Files[Index].Size <= 0 || !GetWriteTime(Disk.Entries[Index].LocalSourcePath, Time)
					|| Time != Files[Index].WriteTime)
					return Error(Out, TEXT("InvalidCookOutput"), Files[Index].Key, TEXT("读回的 Cook 产物为空或读取期间已被替换。"));
			}
			Out.Files = MoveTemp(Files);
			return true;
		}
	};

	static FHotUpdateCookResult ExecuteCook(const FHotUpdateCookEnvironment& Env, const FHotUpdateCookRequest& Request,
		const FHotUpdateCooker::FRunTool& Run, const FHotUpdateSnapshotControl& Control, bool bValidateOnly, bool bLegacyFull)
	{
		FHotUpdateCookResult Out;
		if (Control.Cancelled())
		{
			Error(Out, TEXT("Cancelled"), TEXT("Cook"), TEXT("Cook 已取消。"));
			return Out;
		}
		if (Request.Mode == ECook::None)
		{
			Out.bSuccess = Request.Packages.IsEmpty() && Request.RequiredCookOutputs.IsEmpty();
			if (!Out.bSuccess) Error(Out, TEXT("InvalidCookRequest"), TEXT("None"), TEXT("存在 UE 包时不能省略 Cook 验证。"));
			return Out;
		}
		FLayout Layout;
		if (!Layout.Resolve(Env, Request, bLegacyFull, Out)) return Out;
		TSharedPtr<FJsonObject> Inputs;
		if (!bLegacyFull)
		{
			Inputs = ReadInputs(Env, Request, Control, Out);
			if (!Inputs) return Out;
		}
		const bool bWrite = !bValidateOnly && Request.Mode != ECook::Skip;
		if (bWrite)
		{
			if (!Layout.Capture(Control, Out)) return Out;
			Out.Tool = RunCook(Env, Request, Out.Tool.OutputDirectory, Run);
			if (!Out.Tool.Succeeded())
			{
				Error(Out, TEXT("CookToolFailed"), TEXT("Cook"), Out.Tool.bLaunched
					? FString::Printf(TEXT("Cook 失败，退出码 %d。"), Out.Tool.ExitCode) : FString(TEXT("无法启动 Cook。")));
			}
		}
		if (Control.Cancelled()) Error(Out, TEXT("Cancelled"), TEXT("Cook"), TEXT("工具已退出，Cook 已取消。"));
		if (!Layout.Inspect(Control, Out)) return Out;
		if (bLegacyFull)
		{
			Out.bSuccess = true;
			return Out;
		}
		const FString Fingerprint = Inputs->GetStringField(TEXT("fingerprint"));
		const auto After = ReadInputs(Env, Request, Control, Out);
		if (!After || After->GetStringField(TEXT("fingerprint")) != Fingerprint)
		{
			if (After) Error(Out, TEXT("CookInputMismatch"), TEXT("Cook"), TEXT("执行或核验期间源文件或设置已变化。"));
			Out.Files.Reset();
			return Out;
		}
		if (Control.Cancelled())
		{
			Out.Files.Reset();
			Error(Out, TEXT("Cancelled"), TEXT("Cook"), TEXT("同步 Cook 结果前已取消。"));
			return Out;
		}
		if (!VerifyCache(FHotUpdateCooker::GetCachePath(Env, Request), Inputs.ToSharedRef(), bWrite,
			Layout.Candidates, Layout.Required, Out))
		{
			Out.Files.Reset();
			return Out;
		}
		Out.Checks.CookInputDigest = Request.CookInputDigest.IsEmpty() ? Fingerprint : Request.CookInputDigest;
		Out.Checks.VerifiedCookOutputs = MoveTemp(Layout.Required);
		Out.bSuccess = true;
		return Out;
	}
}

bool FHotUpdateCookRequest::FromPatch(const FHotUpdatePatchPlan& Plan, const FHotUpdateSourceSnapshot& Snapshot,
	FHotUpdateCookRequest& Out)
{
	using ECook = EHotUpdatePatchCookMode;
	if ((Plan.Status != EHotUpdatePatchStatus::Ready && Plan.Status != EHotUpdatePatchStatus::NoChanges)
		|| Plan.PlanDigest.IsEmpty() || HotUpdatePlanning::DigestPlan(Plan) != Plan.PlanDigest
		|| !Snapshot.IsComplete() || Snapshot.Platform != Plan.Identity.Platform || Snapshot.Version != Plan.Identity.TargetVersion)
		return false;

	// 只接受与 03 计划绑定的 02 规范序列。尤其不能把重采后的文件、纹理或依赖绑定到旧 CookInputDigest。
	if (HotUpdateCook::HashSnapshot(Snapshot) != Plan.InputSections.FindRef(TEXT("Sources"))) return false;

	FHotUpdateCookRequest Request;
	Request.Mode = Plan.CookMode;
	Request.Platform = Snapshot.Platform;
	Request.TextureFormat = Snapshot.TextureFormat;
	Request.Format = Plan.EffectiveMode;
	Request.CookInputDigest = Plan.CookInputDigest;
	Request.RequiredCookOutputs = Plan.RequiredCookOutputs;
	// Full/Skip 没有 PackagesToCook。三种模式都从同一份必要主文件清单恢复所覆盖的包（含未入包依赖）。
	TSet<FString> Targets;
	for (const auto& Key : Plan.RequiredCookOutputs)
	{
		if (Key.EndsWith(TEXT(".uasset")) || Key.EndsWith(TEXT(".umap"))) Targets.Add(FPaths::GetBaseFilename(Key, false));
	}
	if (Targets.IsEmpty() != (Plan.CookMode == ECook::None) || Targets.IsEmpty() != Plan.PackagesToPack.IsEmpty()
		|| (!Targets.IsEmpty() && Request.CookInputDigest.IsEmpty())) return false;
	for (const auto& Key : Plan.PackagesToPack) if (!Targets.Contains(Key)) return false;
	TMap<FString, const FHotUpdateSourceEntry*> Entries;
	for (const auto& Entry : Snapshot.Entries)
	{
		if (!Targets.Contains(Entry.Key)) continue;
		if (Entry.Kind != EHotUpdateSourceKind::Package || !Entry.bDependenciesComplete || Entry.SourceHash.IsEmpty()
			|| Entry.SourceBytes <= 0 || Entry.LocalSourcePath.IsEmpty() || Entries.Contains(Entry.Key)) return false;
		Entries.Add(Entry.Key, &Entry);
	}
	TArray<FString> Keys = Plan.CookMode == ECook::Incremental ? Plan.PackagesToCook : Targets.Array();
	if (Keys.Num() != Targets.Num()) return false;
	for (const auto& Key : Keys)
	{
		const auto* Entry = Entries.FindRef(Key);
		if (!Entry || !Targets.Remove(Key) || !Entry->Key.Equals(Key, ESearchCase::CaseSensitive)) return false;
		Request.Packages.Add(*Entry);
	}
	Out = MoveTemp(Request);
	return true;
}

FHotUpdateCookResult FHotUpdateCooker::Cook(const FHotUpdateCookEnvironment& Env, const FHotUpdateCookRequest& Request,
	const FRunTool& Run, const FHotUpdateSnapshotControl& Control)
{
	return HotUpdateCook::ExecuteCook(Env, Request, Run, Control, false, false);
}

FHotUpdateCookResult FHotUpdateCooker::ValidateCookOutputs(const FHotUpdateCookEnvironment& Env,
	const FHotUpdateCookRequest& Request, const FHotUpdateSnapshotControl& Control)
{
	return HotUpdateCook::ExecuteCook(Env, Request, {}, Control, true, false);
}

FHotUpdateCookResult FHotUpdateCooker::CookAll(const FHotUpdateCookEnvironment& Env, EHotUpdateBuildPlatform Platform,
	EHotUpdateBuildContainerMode Format, const FRunTool& Run)
{
	FHotUpdateCookRequest Request;
	Request.Mode = EHotUpdatePatchCookMode::Full;
	Request.Platform = Platform;
	Request.Format = Format;
	return HotUpdateCook::ExecuteCook(Env, Request, Run, {}, false, true);
}
