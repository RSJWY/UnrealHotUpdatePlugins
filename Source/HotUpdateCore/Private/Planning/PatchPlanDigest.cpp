// Copyright czm. All Rights Reserved.

#include "Planning/PatchPlanDigest.h"
#include "Algo/Unique.h"
#include "Containers/StringConv.h"
#include "Core/HotUpdateTypes.h"
#include "Misc/EngineVersion.h"
#include "Misc/SecureHash.h"
#include "Serialization/VarInt.h"

namespace HotUpdatePatchDigest
{
	static bool Before(const FString& A, const FString& B)
	{
		return A.Compare(B, ESearchCase::CaseSensitive) < 0;
	}

	// 02 的序列接收已排序的采集结果。也允许探针和复核从不同枚举顺序重建同一个值。
	static TArray<uint8> StableSource(FHotUpdateSourceSnapshot Source)
	{
		const auto SortEdges = [](FHotUpdateSourceNode& Node)
		{
			auto& Edges = Node.DirectDependencies;
			Edges.Sort([](const auto& A, const auto& B)
			{
				const int32 Order = A.TargetKey.Compare(B.TargetKey, ESearchCase::CaseSensitive);
				return Order != 0 ? Order < 0 : A.Relation < B.Relation;
			});
			Edges.SetNum(Algo::Unique(Edges));
		};
		const auto ByKey = [](const auto& A, const auto& B) { return Before(A.Key, B.Key); };
		Source.Entries.Sort(ByKey);
		Source.TraversalOnly.Sort(ByKey);
		for (auto& Entry : Source.Entries)
		{
			SortEdges(Entry);
			Entry.SelectionReasons.Sort([](const auto& A, const auto& B)
			{
				return A.Origin != B.Origin ? A.Origin < B.Origin : Before(A.Rule, B.Rule);
			});
			Entry.SelectionReasons.SetNum(Algo::Unique(Entry.SelectionReasons));
		}
		for (auto& Node : Source.TraversalOnly) SortEdges(Node);
		Source.Exclusions.Sort([](const auto& A, const auto& B)
		{
			const int32 Order = A.PackageName.Compare(B.PackageName, ESearchCase::CaseSensitive);
			if (Order != 0) return Order < 0;
			return A.Reason != B.Reason ? A.Reason < B.Reason : Before(A.Rule, B.Rule);
		});
		return Source.MakeStableSequence();
	}

	// 与 02 一样使用有长度的 UTF-8 和 VarInt。映射按键；挂载次序、伴随文件次序、路径顺序不排序。
	struct FBytes
	{
		TArray<uint8> Data;

		template<typename T> void Number(T Value)
		{
			uint8 Encoded[9];
			const uint32 Length = WriteVarInt(static_cast<int64>(Value), Encoded);
			Data.Append(Encoded, Length);
		}

		void Text(const FString& Value)
		{
			const FTCHARToUTF8 Encoded(*Value, Value.Len());
			Number(Encoded.Length());
			Data.Append(reinterpret_cast<const uint8*>(Encoded.Get()), Encoded.Length());
		}

		void Strings(const TArray<FString>& Values)
		{
			Number(Values.Num());
			for (const auto& Value : Values) Text(Value);
		}

		template<typename T, typename F> void Map(const TMap<FString, T>& Values, F Write)
		{
			TArray<FString> Keys;
			Values.GenerateKeyArray(Keys);
			Keys.Sort(&Before);
			Number(Keys.Num());
			for (const auto& Key : Keys)
			{
				Text(Key);
				Write(Values.FindChecked(Key));
			}
		}

		void Providers(const TMap<FString, FHotUpdatePatchProvider>& Values)
		{
			Map(Values, [this](const auto& P) { Number(P.Kind); Text(P.OriginVersion); Text(P.ContainerName); });
		}

		void Containers(const TArray<FHotUpdateContainerInfo>& Values)
		{
			const auto File = [this](const FHotUpdateFileInfo& F) { Text(F.Path); Number(F.Size); Text(F.Hash); };
			Number(Values.Num());
			for (const auto& Container : Values)
			{
				Text(Container.ContainerName);
				Text(Container.OriginVersion);
				Number(Container.ContainerType);
				Text(Container.CustomDownloadUrl);
				File(Container.PakFile);
				File(Container.UtocFile);
				File(Container.UcasFile);
				Number(Container.AdditionalFiles.Num());
				for (const auto& Extra : Container.AdditionalFiles) File(Extra);
			}
		}

		void Edges(const TArray<FHotUpdateDependencyEdge>& Values)
		{
			Number(Values.Num());
			for (const auto& Edge : Values)
			{
				Text(Edge.SourceKey);
				Text(Edge.TargetKey);
				Number(Edge.Relation);
				Number(Edge.bTraversed);
			}
		}

		FString Finish() const
		{
			return FSHA1::HashBuffer(Data.GetData(), Data.Num()).ToString().ToLower();
		}
	};

	static FString History(const FHotUpdatePatchBaseline& Base)
	{
		const auto& Source = Base.Source;
		const auto& Manifest = *Source.Manifest;
		FBytes B;
		B.Data = StableSource(Source.Snapshot);
		B.Number(Manifest.PackageKind);
		B.Text(Manifest.VersionInfo.VersionString);
		B.Text(Manifest.VersionInfo.Platform);
		B.Text(Manifest.BaseVersion);
		B.Containers(Manifest.Containers);
		B.Map(Source.LegacyChunkIds, [&](int32 Chunk) { B.Number(Chunk); });
		// 不使用 FileManifestHash：原文字节含 timestamp、换行、字段顺序等非业务输入。
		return B.Finish();
	}

	static FString Dependencies(const FHotUpdateDependencyGraph& Graph)
	{
		FBytes B;
		B.Number(Graph.GetState());
		B.Strings(Graph.GetRoots());
		B.Edges(Graph.GetEdges());
		B.Number(Graph.GetNodes().Num());
		for (const auto& Pair : Graph.GetNodes()) // 02 已按键排序
		{
			B.Text(Pair.Key);
			B.Number(!Pair.Value.UnavailableDeferredReason.IsEmpty());
		}
		return B.Finish();
	}

	static FString Proofs(const FHotUpdatePatchEvidence& Evidence)
	{
		FBytes B;
		B.Number(Evidence.VerifiedAssetFormat);
		B.Number(Evidence.bCookConditionsChanged);
		B.Providers(Evidence.VerifiedProviders);
		auto CanPack = Evidence.VerifiedMissingCanPack.Array();
		CanPack.Sort(&Before);
		B.Strings(CanPack);
		B.Map(Evidence.Missing, [&](const auto& Missing) { B.Number(Missing.Fact); });
		B.Map(Evidence.RequiredSidecars, [&](TArray<FString> Suffixes)
		{
			for (auto& Suffix : Suffixes) Suffix.ToLowerInline();
			Suffixes.Sort(&Before);
			Suffixes.SetNum(Algo::Unique(Suffixes));
			B.Strings(Suffixes);
		});
		return B.Finish();
	}

	static void Changes(FBytes& B, const FHotUpdateSnapshotDiff& Diff)
	{
		B.Number(Diff.Status);
		B.Number(Diff.SourceBytesToPack);
		B.Number(Diff.SourceBytesDelta);
		B.Number(Diff.EstimatedCookPackages);
		B.Strings(Diff.DependencyChanged);
		B.Strings(Diff.DependencyUnknown);
		B.Strings(Diff.CookReview);
		for (const auto* Rows : { &Diff.Added, &Diff.Modified, &Diff.Unchanged, &Diff.Deleted, &Diff.OutOfScope, &Diff.Unknown })
		{
			B.Number(Rows->Num());
			for (const auto& Row : *Rows)
			{
				B.Text(Row.Key);
				B.Number(Row.Kind);
				B.Text(Row.OldHash);
				B.Text(Row.NewHash);
				B.Number(Row.OldSize);
				B.Number(Row.NewSize);
				B.Text(Row.Reason.ToString().ToLower());
				B.Number(Row.bPathKnown);
				B.Edges(Row.Path);
				B.Number(Row.SelectionReasons.Num());
				for (const auto& Reason : Row.SelectionReasons)
				{
					B.Number(Reason.Origin);
					B.Text(Reason.Rule);
				}
			}
		}
	}
}

namespace HotUpdatePlanning
{
	void DigestInputs(const FHotUpdateBuildRequest& Request, const FHotUpdatePatchBaseline& Baseline,
		const FHotUpdateSourceSnapshot& Current, const FHotUpdateDependencyGraph& Graph,
		const FHotUpdatePatchEvidence& Evidence, FHotUpdatePatchPlan& Plan)
	{
		using namespace HotUpdatePatchDigest;
		FBytes Source;
		Source.Data = StableSource(Current);
		FBytes Scope;
		Scope.Text(Current.ScopeDigest);
		Scope.Number(Request.Assets.Source);
		Scope.Number(Request.NonAssets.Source);
		auto& Sections = Plan.InputSections;
		Sections.Add(TEXT("Sources"), Source.Finish());
		Sections.Add(TEXT("Scope"), Scope.Finish());
		Sections.Add(TEXT("Baseline"), History(Baseline));
		Sections.Add(TEXT("Dependencies"), Dependencies(Graph));
		Sections.Add(TEXT("Evidence"), Proofs(Evidence));

		// Cook 来源不绑定调用方式；同一次 Full/Incremental 的产物可由 Skip 逐项核验。
		FBytes Cook;
		Cook.Number(1);
		Cook.Text(Evidence.EngineVersion.IsEmpty() ? FEngineVersion::Current().ToString() : Evidence.EngineVersion);
		Cook.Text(Evidence.BuildOptionsDigest);
		Cook.Number(Request.Platform);
		Cook.Number(Request.TextureFormat);
		Cook.Number(Request.BuildConfiguration);
		Cook.Number(Request.Container.Mode);
		Cook.Number(Request.bIncludeDependencies);

		FBytes Options;
		Options.Text(Cook.Finish());
		Options.Number(Request.Kind);
		Options.Text(Request.TargetVersion);
		Options.Text(Request.ParentVersion);
		Options.Number(Request.CookMode);
		Options.Number(Request.bSkipBuild);
		Options.Text(Request.Container.ContainerName);
		Options.Text(Request.Container.CompressionFormat.TrimStartAndEnd().ToLower());
		Options.Number(Request.Container.CompressionLevel);
		Options.Number(Request.Container.bEncryptContent);
		Options.Number(Request.Container.bEncryptIndex);
		Options.Number(Request.Container.bRequiresLocalKey);
		Sections.Add(TEXT("Configuration"), Options.Finish());
		if (!Plan.RequiredCookOutputs.IsEmpty())
		{
			// Paths 是本机枚举或选择；范围和选中键由 ScopeDigest 和稳定序列表示。
			Cook.Text(Sections.FindChecked(TEXT("Scope")));
			Cook.Text(Sections.FindChecked(TEXT("Sources")));
			Cook.Text(Sections.FindChecked(TEXT("Dependencies")));
			Cook.Strings(Plan.RequiredCookOutputs);
			Plan.CookInputDigest = Cook.Finish();
		}
		FBytes Input;
		Input.Number(1);
		Input.Map(Sections, [&](const auto& Hash) { Input.Text(Hash); });
		Plan.InputDigest = Input.Finish();
	}

	FString DigestPlan(const FHotUpdatePatchPlan& Plan)
	{
		using namespace HotUpdatePatchDigest;
		FBytes B;
		B.Number(1);
		B.Text(Plan.InputDigest);
		B.Map(Plan.InputSections, [&](const auto& Hash) { B.Text(Hash); });
		B.Text(Plan.CookInputDigest);
		B.Number(Plan.Status);
		B.Text(Plan.Identity.TargetVersion);
		B.Text(Plan.Identity.ParentVersion);
		B.Text(Plan.Identity.RootBaseVersion);
		B.Number(Plan.Identity.Platform);
		B.Number(Plan.Identity.RequestedMode);
		B.Number(Plan.Identity.AssetFormat);
		B.Number(Plan.EffectiveMode);
		B.Number(Plan.bCompile);
		B.Number(Plan.CookMode);
		B.Strings(Plan.PackagesToCook);
		B.Strings(Plan.PackagesToPack);
		B.Strings(Plan.FilesToPack);
		B.Map(Plan.PackReasons, [&](FName Reason) { B.Text(Reason.ToString().ToLower()); });
		B.Providers(Plan.Providers);
		B.Containers(Plan.InheritedContainers);
		B.Strings(Plan.RequiredCookOutputs);
		B.Number(Plan.SourceBytesToPack);
		Changes(B, Plan.Diff);
		return B.Finish();
	}
}
