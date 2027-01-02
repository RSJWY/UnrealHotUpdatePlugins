// Copyright czm. All Rights Reserved.

#include "Planning/PatchBaselineResolver.h"
#include "Containers/Set.h"
#include "Core/HotUpdateTypes.h"
#include "Misc/Paths.h"
#include "Snapshot/SourceSnapshotJson.h"

namespace HotUpdateBaseline
{
	using FVersion = FHotUpdateVersionInfo;
	using EPlatform = EHotUpdateBuildPlatform;
	using EMode = EHotUpdateBuildContainerMode;
	using EKind = EHotUpdatePackageKind;

	static FHotUpdatePatchBaseline Failure(FName Code, const FString& Key, const TCHAR* Message, const TCHAR* Remedy)
	{
		FHotUpdatePatchBaseline Result;
		Result.Diagnostics.Add({ Code, EHotUpdateDiagnosticSeverity::Error, TEXT("ResolvePatchBaseline"), Key, Message, Remedy });
		return Result;
	}

	struct FRecord
	{
		FString Version;
		FString Parent;
		FString FileManifestPath;
		EKind Kind = EKind::Base;
	};

	struct FRegistry
	{
		TMap<FVersion, FRecord> Local;
		TSet<FVersion> OtherPlatforms;
	};

	// 与 Editor 的候选表顺序相同，但只读取身份字段。utocPath 也可能指向 UFS Pak，不代表资产格式。
	static bool ReadRegistry(const FHotUpdateBuildPaths& Paths, EPlatform Platform, FRegistry& Registry, FString& Field)
	{
		using namespace HotUpdateSnapshotJson;
		for (const auto& Dir : { Paths.GetBuildRootDir(), Paths.GetVersionsRootDir(), Paths.GetLegacyVersionRootDir() })
		{
			const FString Path = Dir / TEXT("VersionRegistry.json");
			if (!FPaths::FileExists(Path))
			{
				continue;
			}
			Field = TEXT("VersionRegistry.json");
			FObject Root;
			const FArray* Rows = nullptr;
			if (!Load(Path, Root) || !Root->TryGetArrayField(TEXT("versions"), Rows))
			{
				return false;
			}
			for (int32 Index = 0; Index < Rows->Num(); ++Index)
			{
				Field = FString::Printf(TEXT("versions[%d]"), Index);
				const auto* Row = AsObject((*Rows)[Index]);
				FRecord Record;
				int32 PlatformIndex, Kind;
				if (!Row || !String(*Row, TEXT("versionString"), Record.Version)
					|| !Integer(*Row, TEXT("platform"), PlatformIndex, 0, static_cast<int32>(EPlatform::Linux)))
				{
					return false;
				}
				const auto Version = FVersion::FromString(Record.Version);
				if (!Version.bIsValid)
				{
					return false;
				}
				if (PlatformIndex != static_cast<int32>(Platform))
				{
					Registry.OtherPlatforms.Add(Version);
					continue;
				}
				if (Registry.Local.Contains(Version) || !Integer(*Row, TEXT("packageKind"), Kind, 0, 1)
					|| !String(*Row, TEXT("baseVersion"), Record.Parent)
					|| (Row->HasField(TEXT("fileManifestPath")) && !String(*Row, TEXT("fileManifestPath"), Record.FileManifestPath)))
				{
					return false;
				}
				Record.Kind = static_cast<EKind>(Kind);
				Registry.Local.Add(Version, MoveTemp(Record));
			}
			return true;
		}
		return true; // 可移植基线不要求本机已有注册表。
	}

	static FString FindManifest(const FHotUpdateBuildRequest& Request, const FHotUpdateBuildPaths& Paths,
		const FRecord* Registered)
	{
		if (!Request.BaselineFile.IsEmpty())
		{
			return Request.BaselineFile;
		}
		const FString Default = Paths.FindBaseFileManifest(Request.ParentVersion, Request.Platform, Request.TextureFormat);
		if (!Default.IsEmpty() || !Registered || Registered->FileManifestPath.IsEmpty())
		{
			return Default;
		}
		// 只有自动查找自定义输出时才考虑注册表的路径，旧路径迁移仅在内存中生效。
		const FString Moved = Paths.RemapLegacyBuildPath(Registered->FileManifestPath);
		return FPaths::FileExists(Moved) ? Moved : Registered->FileManifestPath;
	}

	// 一条不符合版本顺序的注册边也可能属于环。仅在冲突时追查，包含尚未注册的本次目标。
	static bool HasCycle(const FRegistry& Registry, FVersion Current, const FVersion& Target)
	{
		TSet<FVersion> Seen;
		while (Current != Target)
		{
			const auto* Record = Registry.Local.Find(Current);
			if (!Record || Record->Kind == EKind::Base)
			{
				return false;
			}
			if (Seen.Contains(Current))
			{
				return true;
			}
			Seen.Add(Current);
			Current = FVersion::FromString(Record->Parent);
		}
		return true;
	}

	static bool CheckHistory(const FRegistry& Registry, const FVersion& Target, const FHotUpdateManifest& Manifest,
		FHotUpdatePatchBaseline& Out)
	{
		const auto Reject = [&](FName Code, const FString& Version, const TCHAR* Message)
		{
			Out = Failure(Code, Version, Message, TEXT("请核对该平台版本注册表的直接基准链，选择与原始首包一致的清单和目标版本。"));
			return false;
		};
		const FVersion& Parent = Manifest.VersionInfo;
		if (const auto* Existing = Registry.Local.Find(Target))
		{
			if (Existing->Version != Target.VersionString || Existing->Kind != EKind::Patch || Existing->Parent != Parent.VersionString)
			{
				return Reject(TEXT("RegistryConflict"), Target.VersionString, TEXT("目标版本已有不同的注册身份或直接基准。"));
			}
		}

		// 完整首包可能没有移出容器。其余补丁每版都有自己的可下载容器，且会继承全部历史。
		// 只对来源版本去重和数值排序，不动清单挂载顺序；缺少注册时不推断或补写直接依赖。
		TSet<FString> Origins{ Manifest.BaseVersion, Parent.VersionString };
		for (const auto& Container : Manifest.Containers)
		{
			if (Container.ContainerType == EHotUpdateContainerType::Patch)
			{
				Origins.Add(Container.OriginVersion);
			}
		}
		TArray<FVersion> Versions;
		for (const auto& Origin : Origins)
		{
			Versions.Add(FVersion::FromString(Origin));
		}
		Versions.Sort();
		for (int32 Index = 0; Index < Versions.Num(); ++Index)
		{
			const auto& Version = Versions[Index];
			const auto* Record = Registry.Local.Find(Version);
			if (!Record)
			{
				if (Registry.OtherPlatforms.Contains(Version))
				{
					return Reject(TEXT("RegistryPlatformMismatch"), Version.VersionString, TEXT("历史来源版本只在其他平台注册。"));
				}
				continue;
			}
			// 已知的直接基准必须是首包或历史来源，且不能跳过二者之间的必需来源。
			const bool bMatches = Index == 0
				? Record->Kind == EKind::Base && (Record->Parent.IsEmpty() || Record->Parent == Manifest.BaseVersion)
				: Record->Kind == EKind::Patch && Record->Parent == Versions[Index - 1].VersionString;
			if (!bMatches || Record->Version != Version.VersionString)
			{
				if (HasCycle(Registry, Version, Target))
				{
					return Reject(TEXT("RegistryCycle"), Version.VersionString, TEXT("版本注册表的补丁基准链存在循环。"));
				}
				return Reject(TEXT("RegistryConflict"), Version.VersionString, TEXT("注册类型、直接基准与清单的首包或历史容器来源冲突。"));
			}
		}
		return true;
	}
}

TArray<FHotUpdateContainerInfo> FHotUpdatePatchBaseline::GetInheritedContainers() const
{
	TArray<FHotUpdateContainerInfo> Inherited;
	if (Source.Manifest)
	{
		for (const auto& Container : Source.Manifest->Containers)
		{
			if (Container.ContainerType == EHotUpdateContainerType::Patch)
			{
				Inherited.Add(Container);
			}
		}
	}
	return Inherited;
}

FHotUpdatePatchBaseline FHotUpdatePatchBaselineResolver::Resolve(const FHotUpdateBuildRequest& Request,
	const FHotUpdateBuildPaths& Paths)
{
	using namespace HotUpdateBaseline;
	if (Request.Kind != EHotUpdateBuildKind::Patch || Request.Platform < EPlatform::Windows || Request.Platform > EPlatform::Linux
		|| (Request.Platform == EPlatform::Android && (Request.TextureFormat < EHotUpdateBuildTextureFormat::ETC2
			|| Request.TextureFormat > EHotUpdateBuildTextureFormat::Multi))
		|| (Request.Container.Mode != EMode::Pak && Request.Container.Mode != EMode::IoStore))
	{
		return Failure(TEXT("InvalidPatchRequest"), TEXT("Request"), TEXT("补丁类型、平台、纹理或容器模式无效。"),
			TEXT("请指定补丁目标平台和有效的 Pak 或 IoStore 选项。"));
	}
	const auto Target = FVersion::FromString(Request.TargetVersion);
	const auto Parent = FVersion::FromString(Request.ParentVersion);
	if (!Target.bIsValid || !Parent.bIsValid)
	{
		return Failure(!Target.bIsValid ? TEXT("InvalidTargetVersion") : TEXT("InvalidParentVersion"),
			!Target.bIsValid ? TEXT("TargetVersion") : TEXT("ParentVersion"), TEXT("目标或直接基准版本无效。"),
			TEXT("请明确填写 1–4 段非负整数版本号。"));
	}
	if (!(Target > Parent))
	{
		return Failure(TEXT("InvalidVersionOrder"), TEXT("TargetVersion"), TEXT("目标版本必须高于直接基准版本。"),
			TEXT("请按数字段递增补丁版本，补零不改变版本大小。"));
	}

	FRegistry Registry;
	FString Field;
	if (!ReadRegistry(Paths, Request.Platform, Registry, Field))
	{
		return Failure(TEXT("InvalidRegistry"), Field, TEXT("版本注册表不可读、字段无效或同平台版本重复。"),
			TEXT("请检查 VersionRegistry.json 的 versions 数组并恢复有效记录。"));
	}
	const FString Path = FindManifest(Request, Paths, Registry.Local.Find(Parent));
	if (Path.IsEmpty() || !FPaths::FileExists(Path))
	{
		return Failure(TEXT("MissingBaseline"), Request.ParentVersion, TEXT("找不到指定的基准文件清单。"),
			TEXT("请显式指定该版本和平台的 filemanifest.json。"));
	}
	FHotUpdateSnapshotReadOptions Options;
	Options.Mode = EHotUpdateSnapshotReadMode::Build;
	Options.ExpectedVersion = Request.ParentVersion;
	Options.ExpectedPlatform = FHotUpdateBuildPaths::GetPlatformDirName(Request.Platform); // Android 不含纹理后缀
	auto Source = FHotUpdateSourceSnapshotReader::Read(Path, Options);
	FHotUpdatePatchBaseline Result;
	if (!Source.bSuccess || !Source.Manifest)
	{
		Result.Diagnostics = MoveTemp(Source.Diagnostics);
		return Result;
	}
	if (!CheckHistory(Registry, Target, *Source.Manifest, Result))
	{
		return Result;
	}

	Result.Identity = { Request.TargetVersion, Source.Snapshot.Version, Source.BaseVersion,
		Request.Platform, Source.Snapshot.AssetFormat, Request.Container.Mode };
	Result.Diagnostics = Source.Diagnostics;
	if (Source.AssetFormat.IsEmpty() || Result.Identity.HasFormatMismatch())
	{
		const bool bUnknown = Source.AssetFormat.IsEmpty();
		Result.Diagnostics.Add({ bUnknown ? TEXT("UnknownAssetFormat") : TEXT("AssetFormatMismatch"),
			EHotUpdateDiagnosticSeverity::Warning, TEXT("ResolvePatchBaseline"), TEXT("version.assetFormat"),
			bUnknown ? TEXT("旧基线未记录资产格式。") : TEXT("基线 UE 资产格式与请求的容器模式不同。"),
			TEXT("含 UE 资产变化时需核实并匹配首包格式；仅 UFS 可使用 Pak。") });
	}
	Result.Source = MoveTemp(Source);
	Result.FileManifestPath = Path;
	Result.bSuccess = true;
	return Result;
}
