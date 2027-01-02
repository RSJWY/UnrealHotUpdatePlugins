// Copyright czm. All Rights Reserved.

#include "Planning/PatchPlan.h"
#include "Algo/AnyOf.h"
#include "Algo/Unique.h"
#include "Assets/SourcePaths.h"
#include "Cooker/HotUpdateCookExtensions.h"
#include "Core/HotUpdateIntegrity.h"
#include "Core/HotUpdateTypes.h"
#include "Planning/PatchPlanDigest.h"
#include "Snapshot/SourceSnapshotJson.h"

FHotUpdatePatchPlan::FHotUpdatePatchPlan() = default;
FHotUpdatePatchPlan::~FHotUpdatePatchPlan() = default;
FHotUpdatePatchPlan::FHotUpdatePatchPlan(const FHotUpdatePatchPlan&) = default;
FHotUpdatePatchPlan::FHotUpdatePatchPlan(FHotUpdatePatchPlan&&) noexcept = default;
FHotUpdatePatchPlan& FHotUpdatePatchPlan::operator=(const FHotUpdatePatchPlan&) = default;
FHotUpdatePatchPlan& FHotUpdatePatchPlan::operator=(FHotUpdatePatchPlan&&) noexcept = default;

namespace HotUpdatePlanning
{
	using EMode = EHotUpdateBuildContainerMode;
	using ECook = EHotUpdatePatchCookMode;
	using EProvider = EHotUpdateProviderKind;
	using ESeverity = EHotUpdateDiagnosticSeverity;
	using EStatus = EHotUpdatePatchStatus;
	using ERelation = EHotUpdateSourceRelation;
	using FPlan = FHotUpdatePatchPlan;
	using FGraph = FHotUpdateDependencyGraph;
	using FEvidence = FHotUpdatePatchEvidence;
	using FPackages = TMap<FString, const FHotUpdateSourceEntry*>;
	using HotUpdateSnapshotJson::IsPortablePath;

	static bool Less(const FString& A, const FString& B)
	{
		return A.Compare(B, ESearchCase::CaseSensitive) < 0;
	}

	static void Block(FPlan& Plan, FName Code, const FString& Key, const FString& Message, const TCHAR* Remedy)
	{
		Plan.Diagnostics.Add({ Code, ESeverity::Error, TEXT("AnalyzePatch"), Key, Message, Remedy });
	}

	// 外部诊断可能把本机路径拼在句子里。虚拟键由 ResourceKey 单独保留。
	static bool PortableDetail(const FString& Text)
	{
		return IsPortablePath(Text) && (!Text.Contains(TEXT("/")) || Text.StartsWith(TEXT("/")));
	}

	static void Sanitize(TArray<FHotUpdateDiagnostic>& Diagnostics)
	{
		for (auto& D : Diagnostics)
		{
			if (!IsPortablePath(D.ResourceKey)) D.ResourceKey.Reset();
			if (!PortableDetail(D.Message)) D.Message = TEXT("请按诊断码核对采集结果。");
			if (!PortableDetail(D.Remedy)) D.Remedy.Reset();
		}
	}

	// 只清理采集侧的原始诊断。比较器随后生成的改名提示和排除规则包含已经校验的虚拟路径。
	static const FHotUpdateSourceSnapshot& ForComparison(const FHotUpdateSourceSnapshot& Source,
		FHotUpdateSourceSnapshot& Copy)
	{
		if (Source.Diagnostics.IsEmpty())
		{
			return Source;
		}
		Copy = Source;
		Sanitize(Copy.Diagnostics);
		return Copy;
	}

	static bool PortableSnapshot(const FHotUpdateSourceSnapshot& Snapshot, bool bCurrent)
	{
		const auto PortableNode = [](const FHotUpdateSourceNode& Node)
		{
			return IsPortablePath(Node.Key) && !Node.DirectDependencies.ContainsByPredicate([](const auto& Edge)
			{
				FString Key = Edge.TargetKey;
				return !IsPortablePath(Key) || !HotUpdateSnapshot::NormalizePackage(Key);
			});
		};
		for (const auto& Entry : Snapshot.Entries)
		{
			FString Key = Entry.Key;
			if (!PortableNode(Entry) || (!Entry.ClassPath.IsEmpty() && !IsPortablePath(Entry.ClassPath))
				|| Entry.SourceHash.Contains(TEXT("/")) || Entry.SourceHash.Contains(TEXT("\\"))
				|| Entry.SourceHash.Contains(TEXT(":"))
				|| (bCurrent && Entry.Kind == EHotUpdateSourceKind::Package && !HotUpdateSnapshot::NormalizePackage(Key))
				|| Entry.SelectionReasons.ContainsByPredicate([](const auto& R) { return !R.Rule.IsEmpty() && !IsPortablePath(R.Rule); }))
			{
				return false;
			}
		}
		for (const auto& Node : Snapshot.TraversalOnly)
		{
			if (!PortableNode(Node)) return false;
		}
		return !Snapshot.Exclusions.ContainsByPredicate([](const auto& Item)
		{
			return !IsPortablePath(Item.PackageName) || (!Item.Rule.IsEmpty() && !IsPortablePath(Item.Rule));
		});
	}

	// 只核对冻结值的绑定，不重新查表或解析文件，也不接受比较模式的不完整基线。
	static bool MatchesRequest(const FHotUpdateBuildRequest& Request, const FHotUpdatePatchBaseline& Base,
		const FHotUpdateSourceSnapshot& Current)
	{
		const auto& Id = Base.Identity;
		const auto& Source = Base.Source;
		if (Request.Kind != EHotUpdateBuildKind::Patch || !Base.bSuccess || !Source.bSuccess || !Source.Manifest
			|| Source.Snapshot.Entries.IsEmpty()
			|| (!Request.BaselineFile.IsEmpty() && !Request.BaselineFile.Equals(Base.FileManifestPath, ESearchCase::CaseSensitive))
			|| Request.TargetVersion != Id.TargetVersion || Request.ParentVersion != Id.ParentVersion
			|| Request.Platform != Id.Platform || Request.Container.Mode != Id.RequestedMode
			|| (Id.RequestedMode != EMode::Pak && Id.RequestedMode != EMode::IoStore)
			|| Request.CookMode > EHotUpdateCookMode::Skip
			|| Source.Snapshot.Version != Id.ParentVersion || Source.BaseVersion != Id.RootBaseVersion
			|| Source.Snapshot.Platform != Id.Platform || Source.Snapshot.AssetFormat != Id.AssetFormat
			|| Current.Platform != Id.Platform || Current.Version != Id.TargetVersion || Current.TextureFormat != Request.TextureFormat)
		{
			return false;
		}
		const auto& Manifest = *Source.Manifest;
		auto Root = FHotUpdateVersionInfo::FromString(Id.RootBaseVersion);
		Root.Platform = FHotUpdateBuildPaths::GetPlatformDirName(Id.Platform);
		const auto Target = FHotUpdateVersionInfo::FromString(Id.TargetVersion);
		const auto Parent = FHotUpdateVersionInfo::FromString(Id.ParentVersion);
		FString Error;
		if (!Target.bIsValid || !Parent.bIsValid || !(Target > Parent) || Source.Platform != Root.Platform
			|| Manifest.VersionInfo.VersionString != Id.ParentVersion || Manifest.VersionInfo != Parent
			|| !HotUpdateIntegrity::ValidateManifest(Manifest, Root, {}, false, Error))
		{
			return false;
		}
		for (const auto& Container : Manifest.Containers)
		{
			const auto Origin = FHotUpdateVersionInfo::FromString(Container.OriginVersion);
			if (Origin < Root || Origin > Parent || !IsPortablePath(Container.ContainerName)
				|| Container.ContainerName.Contains(TEXT("/")) || !Container.CustomDownloadUrl.IsEmpty())
			{
				return false;
			}
			for (const auto& File : HotUpdateIntegrity::GetFiles(Container))
			{
				if (!IsPortablePath(File.Path) || !HotUpdateSnapshotJson::IsDigest(File.Hash)) return false;
			}
		}
		return true;
	}

	static FHotUpdatePatchProvider ResolveProvider(const FPlan& Plan, const FString& Key,
		const FHotUpdatePatchProvider* Proof)
	{
		if (Plan.PackReasons.Contains(Key))
		{
			return { EProvider::Current, Plan.Identity.TargetVersion, {} };
		}
		if (!Proof) return {};
		switch (Proof->Kind)
		{
		case EProvider::Base:
			if (Proof->OriginVersion == Plan.Identity.RootBaseVersion && Proof->ContainerName.IsEmpty()) return *Proof;
			break;
		case EProvider::Historical:
			for (const auto& Container : Plan.InheritedContainers)
			{
				if (Container.OriginVersion == Proof->OriginVersion
					&& Container.ContainerName.Equals(Proof->ContainerName, ESearchCase::CaseSensitive)) return *Proof;
			}
			break;
		case EProvider::Engine:
			if (Proof->OriginVersion.IsEmpty() && Proof->ContainerName.IsEmpty()) return *Proof;
			break;
		default:
			break; // 不能由调用方宣称本次已入包
		}
		return {};
	}

	static FString ReferencePath(const FGraph& Graph, int32 Index)
	{
		TArray<FHotUpdateDependencyEdge> Path;
		if (!Graph.FindReferencePath(Index, Path))
		{
			Path.Add(Graph.GetEdges()[Index]);
		}
		FString Text = Path[0].SourceKey;
		for (const auto& Edge : Path)
		{
			Text += TEXT(" -> ");
			Text += Edge.TargetKey;
		}
		return Text;
	}

	// 从实际变更包出发；硬引用不受软依赖选择开关影响。只遍历的节点没有可发送给 Cook 的源记录。
	static TArray<FString> CookClosure(const FGraph& Graph, const FPackages& Packages, bool bIncludeDependencies,
		const TArray<FString>& Changed, TSet<FString>& Required)
	{
		TArray<FString> Queue = Changed;
		TSet<FString> Seen;
		TArray<FString> Cook;
		for (int32 Index = 0; Index < Queue.Num(); ++Index)
		{
			bool bSeen = false;
			Seen.Add(Queue[Index], &bSeen);
			if (bSeen) continue;
			if (Packages.Contains(Queue[Index])) Cook.Add(Queue[Index]);
			const auto* Node = Graph.FindNode(Queue[Index]);
			if (!Node) continue;
			for (const int32 Child : Node->ChildEdges)
			{
				const auto& Edge = Graph.GetEdges()[Child];
				if (Edge.Relation == ERelation::Hard)
				{
					Required.Add(Edge.TargetKey);
				}
				else if (!bIncludeDependencies || !Edge.bTraversed)
				{
					continue;
				}
				Queue.Add(Edge.TargetKey);
			}
		}
		Cook.Sort(&Less);
		return Cook;
	}

	static void CheckProviders(const FGraph& Graph, const FPackages& Packages, const FEvidence& Evidence,
		const TSet<FString>& Required, FPlan& Plan)
	{
		for (const auto& Pair : Graph.GetNodes())
		{
			const auto& Key = Pair.Key;
			const auto& Node = Pair.Value;
			if ((Node.Source == EHotUpdateDependencySource::Entry || Node.Source == EHotUpdateDependencySource::TraversalOnly)
				&& Node.Kind != EHotUpdateDependencyKind::UFS && !Node.bDependenciesComplete)
			{
				Block(Plan, TEXT("IncompleteScan"), Key, TEXT("当前 UE 包或只遍历包的直接依赖未知。"), TEXT("请重新采集直接依赖。"));
			}
			if (Node.ParentEdges.IsEmpty() && !Plan.PackReasons.Contains(Key)) continue;
			if (Node.Kind == EHotUpdateDependencyKind::UFS)
			{
				if (!Node.ParentEdges.IsEmpty())
				{
					Block(Plan, TEXT("InvalidDependency"), Key, TEXT("非资产文件不能作为 UE 的引用目标。"), TEXT("请核对依赖目标的类型。"));
				}
				continue;
			}
			const auto* Proof = Evidence.VerifiedProviders.Find(Key);
			auto Provider = ResolveProvider(Plan, Key, Proof);
			if (Provider.Kind != EProvider::Current)
			{
				if (Evidence.VerifiedMissingCanPack.Contains(Key) && Required.Contains(Key) && !Proof
					&& Packages.Contains(Key) && Node.Exclusions.IsEmpty() && Node.bDependenciesComplete)
				{
					Plan.PackagesToPack.Add(Key);
					Plan.PackReasons.Add(Key, TEXT("MissingProvider"));
					Plan.SourceBytesToPack += Packages.FindChecked(Key)->SourceBytes;
					Provider = { EProvider::Current, Plan.Identity.TargetVersion, {} };
				}
				else if (!Node.UnavailableDeferredReason.IsEmpty() || Evidence.VerifiedMissingCanPack.Contains(Key))
				{
					Provider = {};
				}
			}
			Plan.Providers.Add(Key, Provider);
			if (Provider.Kind != EProvider::Unknown) continue;
			for (const int32 Index : Node.ParentEdges)
			{
				if (Graph.GetEdges()[Index].Relation == ERelation::Hard)
				{
					Block(Plan, TEXT("MissingProvider"), Key, TEXT("无法证明硬引用目标可用：") + ReferencePath(Graph, Index),
						TEXT("请核实首包、历史容器或引擎实物；确认缺失且允许补入时提供完整源记录。"));
					break;
				}
			}
		}
	}

	static void SelectFormat(const FHotUpdatePatchBaseline& Base, const FEvidence& Evidence, EMode SnapshotMode, FPlan& Plan)
	{
		auto& Id = Plan.Identity;
		const auto Verified = Evidence.VerifiedAssetFormat;
		const auto Recorded = Base.Source.AssetFormat.IsEmpty() ? EMode::ProjectDefault
			: Base.Source.AssetFormat == TEXT("iostore") ? EMode::IoStore : EMode::Pak;
		if (Recorded != Id.AssetFormat || (Recorded == EMode::Pak && Base.Source.AssetFormat != TEXT("pak"))
			|| Verified > EMode::IoStore || (Verified != EMode::ProjectDefault && Recorded != EMode::ProjectDefault && Recorded != Verified))
		{
			Block(Plan, TEXT("ConflictingAssetFormat"), TEXT("version.assetFormat"), TEXT("基线格式与核实结果不一致。"),
				TEXT("请重新读取原始清单并核对首包。"));
			return;
		}
		if (Id.AssetFormat == EMode::ProjectDefault)
		{
			Id.AssetFormat = Verified;
		}
		if (Plan.PackagesToPack.IsEmpty())
		{
			if (!Plan.FilesToPack.IsEmpty()) Plan.EffectiveMode = EMode::Pak;
			return;
		}
		Plan.EffectiveMode = Id.RequestedMode;
		if (SnapshotMode != EMode::ProjectDefault && SnapshotMode != Id.RequestedMode)
		{
			Block(Plan, TEXT("ConflictingAssetFormat"), TEXT("Current.AssetFormat"), TEXT("当前快照与请求的 UE 资产格式不一致。"),
				TEXT("请按当前容器选项重新采集源快照。"));
		}
		else if (Id.AssetFormat == EMode::ProjectDefault)
		{
			Block(Plan, TEXT("UnknownAssetFormat"), TEXT("version.assetFormat"), TEXT("旧清单未记录 UE 资产格式，不能直接采用请求值。"),
				TEXT("请核实原首包的实际 UE 格式后重新分析。"));
		}
		else if (Id.HasFormatMismatch())
		{
			Block(Plan, TEXT("AssetFormatMismatch"), TEXT("version.assetFormat"),
				Id.AssetFormat == EMode::IoStore ? TEXT("首包使用 IoStore，不能用 Pak 更新 UE 资产。") : TEXT("首包使用 Pak，不能用 IoStore 更新 UE 资产。"),
				TEXT("请选择与首包一致的 UE 资产格式。"));
		}
	}

	static void CookOutputs(const TArray<FString>& Cook, const FPackages& Packages, const FEvidence& Evidence, FPlan& Plan)
	{
		for (const FString& Key : Cook)
		{
			const auto& Entry = *Packages.FindChecked(Key);
			const bool bMap = Entry.ClassPath == TEXT("/Script/Engine.World")
				|| Entry.SelectionReasons.ContainsByPredicate([](const auto& R) { return R.Origin == EHotUpdateInputOrigin::MapsToCook; });
			Plan.RequiredCookOutputs.Add(Key + (bMap ? TEXT(".umap") : TEXT(".uasset")));
			if (const auto* Sidecars = Evidence.RequiredSidecars.Find(Key))
			{
				for (const FString& Suffix : *Sidecars)
				{
					if (Algo::AnyOf(HotUpdateCook::SidecarExtensions, [&](const TCHAR* Ext) { return Suffix == Ext; }))
					{
						Plan.RequiredCookOutputs.Add(Key + Suffix.ToLower());
					}
					else
					{
						Block(Plan, TEXT("InvalidCookOutput"), Key, TEXT("无法识别必需的 Cook 伴随文件后缀。"), TEXT("请核对目标平台的产物记录。"));
					}
				}
			}
		}
		if (Plan.EffectiveMode == EMode::IoStore)
		{
			Plan.RequiredCookOutputs.Add(TEXT("packagestore.manifest"));
			Plan.RequiredCookOutputs.Add(TEXT("scriptobjects.bin"));
		}
		Plan.RequiredCookOutputs.Sort(&Less);
		Plan.RequiredCookOutputs.SetNum(Algo::Unique(Plan.RequiredCookOutputs));
	}

	FPlan AnalyzePatch(const FHotUpdateBuildRequest& Request, const FHotUpdatePatchBaseline& Baseline,
		const FHotUpdateSourceSnapshot& Current, const FGraph& Graph, const FEvidence& Evidence)
	{
		FPlan Plan;
		Plan.Diagnostics = Baseline.Diagnostics;
		Sanitize(Plan.Diagnostics);
		if (!MatchesRequest(Request, Baseline, Current))
		{
			Block(Plan, TEXT("InvalidPatchInputs"), TEXT("Identity"), TEXT("补丁请求、基准与本次快照的身份不匹配或基准解析未通过。"),
				TEXT("请按本次请求重新解析基准并采集。"));
			return Plan;
		}
		if (!PortableSnapshot(Baseline.Source.Snapshot, false) || !PortableSnapshot(Current, true))
		{
			Block(Plan, TEXT("UnmappedPath"), TEXT("Snapshot"), TEXT("源记录含不安全的键、引用或选择规则。"), TEXT("请按虚拟挂载键重新采集。"));
			return Plan;
		}
		Plan.Identity = Baseline.Identity;
		Plan.InheritedContainers = Baseline.GetInheritedContainers();
		FHotUpdateDiffOptions Options;
		Options.CurrentGraph = &Graph;
		Options.Missing = Evidence.Missing;
		for (auto& Pair : Options.Missing)
		{
			if (!PortableDetail(Pair.Value.Detail)) Pair.Value.Detail.Reset();
		}
		Options.bCookConditionsChanged = Evidence.bCookConditionsChanged;
		FHotUpdateSourceSnapshot BaseCopy, CurrentCopy;
		Plan.Diff = HotUpdateDiff::CompareSnapshots(ForComparison(Baseline.Source.Snapshot, BaseCopy),
			ForComparison(Current, CurrentCopy), Options);
		Plan.Diagnostics.Append(Plan.Diff.Diagnostics);
		if (Plan.Diff.Status == EHotUpdateDiffStatus::Blocked) return Plan;

		FPackages Packages;
		for (const auto& Entry : Current.Entries)
		{
			if (Entry.Kind != EHotUpdateSourceKind::Package) continue;
			Packages.Add(Entry.Key, &Entry);
		}
		Plan.SourceBytesToPack = Plan.Diff.SourceBytesToPack;
		for (const auto* Changes : { &Plan.Diff.Added, &Plan.Diff.Modified })
		{
			for (const auto& Change : *Changes)
			{
				(Change.Kind == EHotUpdateSourceKind::Package ? Plan.PackagesToPack : Plan.FilesToPack).Add(Change.Key);
				Plan.PackReasons.Add(Change.Key, Change.Reason);
			}
		}
		TSet<FString> Required;
		auto Cook = CookClosure(Graph, Packages, Request.bIncludeDependencies, Plan.PackagesToPack, Required);
		CheckProviders(Graph, Packages, Evidence, Required, Plan);
		Plan.PackagesToPack.Sort(&Less);
		Plan.FilesToPack.Sort(&Less);
		Plan.PackReasons.KeySort(&Less);
		SelectFormat(Baseline, Evidence, Current.AssetFormat, Plan);
		if (!Plan.PackagesToPack.IsEmpty())
		{
			CookOutputs(Cook, Packages, Evidence, Plan);
			switch (Request.CookMode)
			{
			case EHotUpdateCookMode::Full: Plan.CookMode = ECook::Full; break;
			case EHotUpdateCookMode::Incremental:
				Plan.CookMode = ECook::Incremental;
				Plan.PackagesToCook = MoveTemp(Cook);
				break;
			case EHotUpdateCookMode::Skip: Plan.CookMode = ECook::Skip; break;
			}
		}
		Plan.Diagnostics.StableSort([](const auto& A, const auto& B) { return A.Severity > B.Severity; });
		if (!Plan.Diagnostics.ContainsByPredicate([](const auto& D) { return D.Severity == ESeverity::Error; }))
		{
			Plan.Status = Plan.PackReasons.IsEmpty() ? EStatus::NoChanges : EStatus::Ready;
			Plan.bCompile = !Request.bSkipBuild && (Plan.CookMode == ECook::Full || Plan.CookMode == ECook::Incremental);
		}
		else
		{
			const auto NoChanges = [](const auto& D) { return D.Code == TEXT("NoChanges"); };
			Plan.Diagnostics.RemoveAll(NoChanges);
			Plan.Diff.Diagnostics.RemoveAll(NoChanges);
		}
		DigestInputs(Request, Baseline, Current, Graph, Evidence, Plan);
		Plan.PlanDigest = DigestPlan(Plan);
		return Plan;
	}
}
