// Copyright czm. All Rights Reserved.

#pragma once

#include "Planning/PatchPlan.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Core/HotUpdateTypes.h"

namespace HotUpdatePatchAnalysisTests
{
	using EStatus = EHotUpdatePatchStatus;
	using EMode = EHotUpdateBuildContainerMode;
	using ECook = EHotUpdatePatchCookMode;
	using EProvider = EHotUpdateProviderKind;
	inline const FString Map = TEXT("/Game/Test/Map");
	inline const FString Hero = TEXT("/Game/Test/Hero");
	inline const FString Body = TEXT("/Game/Test/Body");
	inline const FString Icon = TEXT("/Game/Test/Icon");
	inline const FString File = TEXT("/Game/Test/tuning.json");

	inline FHotUpdateSourceSnapshot Snapshot(int32 Patch)
	{
		FHotUpdateSourceSnapshot S;
		S.Status = EHotUpdateInputStatus::Ready;
		S.Version = FString::Printf(TEXT("1.0.%d"), Patch);
		S.AssetFormat = EMode::IoStore;
		S.ScopeDigest = TEXT("original");
		const auto Add = [&](const FString& Key, const TCHAR* Hash, int64 Bytes) -> FHotUpdateSourceEntry&
		{
			auto& Entry = S.Entries.AddDefaulted_GetRef();
			Entry.Key = Key;
			Entry.SourceHash = Hash;
			Entry.SourceBytes = Bytes;
			Entry.bSelectionKnown = Entry.bDependenciesComplete = true;
			return Entry;
		};
		auto& World = Add(Map, TEXT("m1"), 10);
		World.ClassPath = TEXT("/Script/Engine.World");
		World.SelectionReasons.Add({ EHotUpdateInputOrigin::MapsToCook, Map });
		World.DirectDependencies.Add({ Hero });
		auto& Player = Add(Hero, Patch ? TEXT("h2") : TEXT("h1"), Patch ? 16 : 20);
		Player.DirectDependencies.Add({ Body });
		if (Patch)
		{
			Player.DirectDependencies.Add({ Icon, EHotUpdateSourceRelation::Soft });
			Add(Icon, TEXT("i1"), 6).SelectionReasons.Add({ EHotUpdateInputOrigin::AlwaysCook, TEXT("/Game/Test") });
		}
		Add(Body, TEXT("b1"), 12);
		auto& Tuning = Add(File, Patch == 2 ? TEXT("t2") : TEXT("t1"), 8);
		Tuning.Kind = EHotUpdateSourceKind::UFS;
		Tuning.SelectionReasons.Add({ EHotUpdateInputOrigin::StageAsUFS, TEXT("/Game/Test") });
		return S;
	}

	inline FHotUpdatePatchInputs Sample(int32 Parent = 0, int32 Target = 1)
	{
		FHotUpdatePatchInputs In;
		auto& Base = In.Baseline;
		auto& Request = In.Request;
		In.Current = Snapshot(Target);
		Base.Source.Snapshot = Snapshot(Parent);
		Request.Kind = EHotUpdateBuildKind::Patch;
		Request.TargetVersion = In.Current.Version;
		Request.ParentVersion = Base.Source.Snapshot.Version;
		Request.CookMode = EHotUpdateCookMode::Incremental;
		Request.Container.Mode = EMode::IoStore;
		Base.bSuccess = Base.Source.bSuccess = true;
		Base.Source.Platform = TEXT("Windows");
		Base.Source.BaseVersion = TEXT("1.0.0");
		Base.Source.AssetFormat = TEXT("iostore");
		Base.Identity = { Request.TargetVersion, Request.ParentVersion, Base.Source.BaseVersion,
			Request.Platform, EMode::IoStore, Request.Container.Mode };
		auto Manifest = MakeShared<FHotUpdateManifest>();
		Manifest->VersionInfo = FHotUpdateVersionInfo::FromString(Request.ParentVersion);
		Manifest->VersionInfo.Platform = Base.Source.Platform;
		Manifest->BaseVersion = Base.Source.BaseVersion;
		Base.Source.Manifest = Manifest;
		In.Evidence.VerifiedProviders.Add(Body, { EProvider::Base, Manifest->BaseVersion, {} });
		if (Parent)
		{
			Manifest->PackageKind = EHotUpdatePackageKind::Patch;
			auto& Container = Manifest->Containers.AddDefaulted_GetRef();
			Container.ContainerName = TEXT("First");
			Container.ContainerType = EHotUpdateContainerType::Patch;
			Container.OriginVersion = Request.ParentVersion;
			const auto Fill = [](FHotUpdateFileInfo& Info, const TCHAR* Path)
			{
				Info.Path = Path;
				Info.Size = 10;
				Info.Hash = FString::ChrN(40, TEXT('a'));
			};
			Fill(Container.PakFile, TEXT("Paks/First.pak"));
			Fill(Container.UtocFile, TEXT("Paks/First.utoc"));
			Fill(Container.UcasFile, TEXT("Paks/First.ucas"));
			Fill(Container.AdditionalFiles.AddDefaulted_GetRef(), TEXT("Paks/First_s1.ucas"));
			Fill(Container.AdditionalFiles.AddDefaulted_GetRef(), TEXT("Paks/First.sig"));
			for (const auto& Key : { Hero, Icon })
			{
				In.Evidence.VerifiedProviders.Add(Key, { EProvider::Historical, Request.ParentVersion, Container.ContainerName });
			}
		}
		In.Graph = FHotUpdateDependencyGraph::Build(In.Current, EHotUpdateBuildDependency::IncludeAll);
		return In;
	}

	inline bool Has(const FHotUpdatePatchPlan& Plan, FName Code, const FString& Key = {})
	{
		return Plan.Diagnostics.ContainsByPredicate([&](const auto& D)
		{
			return D.Code == Code && (Key.IsEmpty() || D.ResourceKey == Key);
		});
	}

	inline void RebuildGraph(FHotUpdatePatchInputs& In)
	{
		In.Graph = FHotUpdateDependencyGraph::Build(In.Current, EHotUpdateBuildDependency::IncludeAll);
	}
}

#endif
