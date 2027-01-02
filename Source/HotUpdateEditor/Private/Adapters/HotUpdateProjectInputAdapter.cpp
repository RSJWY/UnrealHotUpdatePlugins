// Copyright czm. All Rights Reserved.

#include "Adapters/HotUpdateProjectInputAdapter.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Set.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFile.h"
#include "HotUpdatePackageHelper.h"
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "Misc/Paths.h"
#include "Settings/ProjectPackagingSettings.h"
#include "UObject/CoreRedirects.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

namespace HotUpdateProjectInput
{
	using EOrigin = EHotUpdateInputOrigin;
	using ESource = EHotUpdateInputSource;
	using EState = EHotUpdateInputRegistryState;
	using EStep = EHotUpdateInputRegistryStep;

	static bool Reject(FHotUpdateDiagnostic& Error, FName Code, const FString& Key, const TCHAR* Message)
	{
		Error = { Code, EHotUpdateDiagnosticSeverity::Error, TEXT("CollectInputs"), Key,
			Message, TEXT("请检查打包设置、选择的文件和当前挂载点。") };
		return false;
	}

	static bool IsStagedFile(const FString& File)
	{
		const FString Ext = FPaths::GetExtension(File);
		return !FHotUpdatePackageHelper::IsUAssetExtension(Ext)
			&& Ext != TEXT("uexp") && Ext != TEXT("ubulk") && Ext != TEXT("uptnl");
	}

	static bool ReadStagedDirectory(const FString& Path, FHotUpdateInputSelection& Out,
		const FHotUpdateInputControl& Control, FHotUpdateDiagnostic& Error)
	{
		FString Content = FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir());
		FPaths::NormalizeDirectoryName(Content);
		FString Directory = FPaths::ConvertRelativePathToFull(Content / Path);
		FPaths::NormalizeDirectoryName(Directory);
		if (!FPaths::IsRelative(Path) || Path.Contains(TEXT(":")) || !FPaths::IsUnderDirectory(Directory, Content))
		{
			return Reject(Error, TEXT("UnmappedPath"), Path, TEXT("UFS 目录必须位于项目 Content 下。"));
		}
		const FString Rule = TEXT("/Game") + Directory.RightChop(Content.Len());
		Out.Rules.StageAsUFSDirectories.AddUnique(Rule);
		IPlatformFile& Files = IPlatformFile::GetPlatformPhysical();
		const bool bRead = Files.IterateDirectoryRecursively(*Directory, [&](const TCHAR* Filename, bool bDirectory)
		{
			if (Control.Cancelled())
			{
				return false;
			}
			if (!bDirectory && IsStagedFile(Filename))
			{
				Out.UFSFiles.Add({ FPaths::ConvertRelativePathToFull(Filename), { EOrigin::StageAsUFS, Rule } });
			}
			return true;
		});
		return bRead || Reject(Error, TEXT("DirectoryReadFailed"), Rule, TEXT("无法完整枚举 UFS 目录。"));
	}

	static bool ReadAdditionalDirectory(const FString& Path, FHotUpdateInputSelection& Out,
		const FHotUpdateInputControl& Control, FHotUpdateDiagnostic& Error)
	{
		FString Rule = Path.TrimStartAndEnd();
		FPaths::NormalizeDirectoryName(Rule);
		FString Directory;
		if (Rule.Contains(TEXT("..")) || Rule.Contains(TEXT(":")) || !FPackageName::TryConvertLongPackageNameToFilename(Rule, Directory))
		{
			return Reject(Error, TEXT("UnmappedPath"), Path, TEXT("附加目录不是已挂载的包目录。"));
		}
		if (!FPaths::DirectoryExists(Directory))
		{
			return Reject(Error, TEXT("DirectoryReadFailed"), Rule, TEXT("找不到附加目录。"));
		}
		Out.Rules.AdditionalDirectories.AddUnique(Rule);
		// 按旧首包 FindPackagesInDirectory 的磁盘包头口径枚举；该 API 自身不返回枚举失败。
		Directory = FPaths::ConvertRelativePathToFull(Directory);
		const bool bRead = IFileManager::Get().IterateDirectoryRecursively(*Directory, [&](const TCHAR* Filename, bool bDirectory)
		{
			if (Control.Cancelled())
			{
				return false;
			}
			const EPackageExtension Ext = FPackagePath::ParseExtension(Filename);
			if (bDirectory || (!FPackageName::IsPackageExtension(Ext) && !FPackageName::IsTextPackageExtension(Ext)))
			{
				return true;
			}
			FString Name;
			if (!FPackageName::TryConvertFilenameToLongPackageName(FString(Filename), Name))
			{
				return false;
			}
			Out.PackageRoots.Add({ MoveTemp(Name), { EOrigin::AdditionalDirectory, Rule } });
			return true;
		});
		return bRead || Reject(Error, TEXT("DirectoryReadFailed"), Rule, TEXT("无法完整枚举附加目录。"));
	}

	static bool ReadSelectedPackages(const FHotUpdateBuildInputs& Inputs, FHotUpdateInputSelection& Out,
		const FHotUpdateInputControl& Control, FHotUpdateDiagnostic& Error)
	{
		const EOrigin Origin = Inputs.Source == ESource::Collected ? EOrigin::Collected : EOrigin::Explicit;
		for (const FString& Path : Inputs.Paths)
		{
			if (Control.Cancelled())
			{
				return false;
			}
			FString Name = Path;
			FPaths::NormalizeFilename(Name);
			if (FPackageName::IsPackageFilename(Name))
			{
				FString Actual;
				if (!FPackageName::TryConvertFilenameToLongPackageName(Name, Actual)
					|| !FPackageName::DoesPackageExist(Actual, &Name) || !FPaths::IsSamePath(Name, Path))
				{
					return Reject(Error, TEXT("UnmappedPath"), Path, TEXT("所选文件不能唯一解析为已挂载的包。"));
				}
				Name = MoveTemp(Actual);
			}
			if (!FPackageName::IsValidLongPackageName(Name, true))
			{
				return Reject(Error, TEXT("UnmappedPath"), Path, TEXT("无效的输入包名。"));
			}
			Out.PackageRoots.Add({ MoveTemp(Name), { Origin, {} } });
		}
		return true;
	}

	static bool ReadSelectedFiles(const FHotUpdateBuildInputs& Inputs, FHotUpdateInputSelection& Out,
		const FHotUpdateInputControl& Control, FHotUpdateDiagnostic& Error)
	{
		const EOrigin Origin = Inputs.Source == ESource::Collected ? EOrigin::Collected : EOrigin::Explicit;
		for (const FString& Path : Inputs.Paths)
		{
			if (Control.Cancelled())
			{
				return false;
			}
			if (Path.IsEmpty() || !FPaths::FileExists(Path))
			{
				return Reject(Error, TEXT("MissingFile"), Path, TEXT("所选非资产文件不存在。"));
			}
			if (!IsStagedFile(Path) || !FPaths::IsUnderDirectory(Path, FPaths::ProjectContentDir()))
			{
				return Reject(Error, TEXT("UnmappedPath"), Path, TEXT("所选文件不是项目 Content 下的 UFS 文件。"));
			}
			Out.UFSFiles.Add({ FPaths::ConvertRelativePathToFull(Path), { Origin, {} } });
		}
		return true;
	}

	class FProjectSource final : public IHotUpdateProjectInputSource
	{
	public:
		FProjectSource(const FHotUpdateBuildRequest& InRequest, const TArray<FString>& InDirectories)
			: Request(InRequest), AdditionalDirectories(InDirectories)
		{
		}

		virtual EState RegistryStep(EStep Step) override
		{
			Registry = IAssetRegistry::Get();
			if (!Registry)
			{
				return EState::Unavailable;
			}
			if (Step == EStep::Begin && !Registry->IsSearchAllAssets())
			{
				Registry->SearchAllAssets(false);
			}
			else if (Step == EStep::Tick && Registry->IsGathering())
			{
				Registry->Tick(0.0f); // 非负时间片，不要求一次性冲刷全表。
			}
			if (!Registry->IsSearchAllAssets())
			{
				return EState::Unavailable;
			}
			return Registry->IsGathering() ? EState::Gathering : EState::Ready;
		}

		virtual bool ReadSelection(FHotUpdateInputSelection& Out, const FHotUpdateInputControl& Control,
			FHotUpdateDiagnostic& Error) override
		{
			const bool bProject = Request.Kind != EHotUpdateBuildKind::Custom;
			const bool bReadPackages = bProject && Request.Assets.Source == ESource::Uncollected;
			const bool bReadFiles = bProject && Request.NonAssets.Source == ESource::Uncollected;
			if (Request.Kind > EHotUpdateBuildKind::Custom || Request.Assets.Source > ESource::Explicit
				|| Request.NonAssets.Source > ESource::Explicit
				|| (Request.Assets.Source == ESource::Uncollected && !Request.Assets.Paths.IsEmpty())
				|| (Request.NonAssets.Source == ESource::Uncollected && !Request.NonAssets.Paths.IsEmpty())
				|| (!bReadPackages && !AdditionalDirectories.IsEmpty()))
			{
				return Reject(Error, TEXT("InvalidInputSource"), {}, TEXT("选择范围与收集状态不一致。"));
			}
			Out.Rules.Assets = Request.Assets.Source;
			Out.Rules.NonAssets = Request.NonAssets.Source;
			Out.Rules.bIncludeDependencies = bReadPackages && Request.bIncludeDependencies;
			TArray<FString> Mounts;
			FPackageName::QueryRootContentPaths(Mounts);
			for (const FString& Root : Mounts)
			{
				FString Directory;
				if (!FPackageName::TryConvertLongPackageNameToFilename(Root, Directory))
				{
					return Reject(Error, TEXT("UnmappedPath"), Root, TEXT("无法读取已注册的挂载点。"));
				}
				Out.Mounts.Add(Root, FPaths::ConvertRelativePathToFull(Directory));
			}
			const UProjectPackagingSettings* Settings = nullptr;
			if (bReadPackages || bReadFiles)
			{
				Settings = GetDefault<UProjectPackagingSettings>();
				if (!Settings)
				{
					return Reject(Error, TEXT("SettingsUnavailable"), {}, TEXT("无法读取项目打包设置。"));
				}
			}
			if (bReadPackages)
			{
				if (!ReadPackagingRules(*Settings, Out, Control, Error))
				{
					return false;
				}
				for (const FString& Path : AdditionalDirectories)
				{
					if (Control.Cancelled() || !ReadAdditionalDirectory(Path, Out, Control, Error))
					{
						return false;
					}
				}
			}
			else if (!ReadSelectedPackages(Request.Assets, Out, Control, Error))
			{
				return false;
			}
			if (!bReadFiles)
			{
				return ReadSelectedFiles(Request.NonAssets, Out, Control, Error);
			}
			for (const FDirectoryPath& Dir : Settings->DirectoriesToAlwaysStageAsUFS)
			{
				if (!Dir.Path.IsEmpty() && (Control.Cancelled() || !ReadStagedDirectory(Dir.Path, Out, Control, Error)))
				{
					return false;
				}
			}
			return true;
		}

		virtual FHotUpdatePackageFacts ReadPackage(const FString& Name) override
		{
			FHotUpdatePackageFacts Facts;
			if (FPackageName::IsScriptPackage(Name) || FPackageName::IsMemoryPackage(Name))
			{
				Facts.Kind = EHotUpdateInputPackageKind::NonFile;
				return Facts;
			}
			if (FHotUpdatePackageHelper::IsExternalAsset(Name))
			{
				Facts.Kind = EHotUpdateInputPackageKind::External;
			}
			const UPackage* Loaded = FindPackage(nullptr, *Name);
			Facts.bDirty = Loaded && Loaded->IsDirty();
			FString File;
			if (Facts.bDirty || !FPackageName::DoesPackageExist(Name, &File) || !FPaths::FileExists(File))
			{
				return Facts;
			}
			Facts.LocalSourcePath = FPaths::ConvertRelativePathToFull(File);
			const FName PackageName(*Name);
			TArray<FAssetData> Assets;
			if (!Registry->GetAssetsByPackageName(PackageName, Assets, true))
			{
				return Facts;
			}
			const FName MainAsset = FPackageName::GetShortFName(PackageName);
			for (const FAssetData& Asset : Assets)
			{
				if (Assets.Num() == 1 || Asset.AssetName == MainAsset)
				{
					// Commandlet 的磁盘注册表可能仍给出重命名前的类，而编辑器已应用重定向。
					Facts.ClassPath = FCoreRedirects::GetRedirectedName(ECoreRedirectFlags::Type_Class,
						FCoreRedirectObjectName(Asset.AssetClassPath)).ToString();
					break;
				}
			}

			// UE 5.9 在这个重载逐边返回属性，Soft 即不含 Hard；同一目标可同时有两种关系。
			TArray<FAssetDependency> Dependencies;
			Facts.bDependenciesComplete = Registry->GetDependencies(FAssetIdentifier(PackageName), Dependencies,
				UE::AssetRegistry::EDependencyCategory::Package);
			TSet<FName> HardTargets;
			TSet<FName> SoftTargets;
			for (const FAssetDependency& Dependency : Dependencies)
			{
				const FName Target = Dependency.AssetId.PackageName;
				if (Target.IsNone())
				{
					Facts.bDependenciesComplete = false;
					continue;
				}
				const bool bHard = EnumHasAnyFlags(Dependency.Properties, UE::AssetRegistry::EDependencyProperty::Hard);
				bool bAlreadySeen = false;
				(bHard ? HardTargets : SoftTargets).Add(Target, &bAlreadySeen);
				if (!bAlreadySeen)
				{
					(bHard ? Facts.HardDependencies : Facts.SoftDependencies).Add(Target.ToString());
				}
			}
			return Facts;
		}

	private:
		bool ReadPackagingRules(const UProjectPackagingSettings& Settings, FHotUpdateInputSelection& Out,
			const FHotUpdateInputControl& Control, FHotUpdateDiagnostic& Error) const
		{
			Out.Rules.bSkipEditorContent = Settings.bSkipEditorContent;
			for (const FDirectoryPath& Dir : Settings.DirectoriesToNeverCook)
			{
				if (!Dir.Path.IsEmpty())
				{
					// 旧 ShouldExcludeAsset 只补前导斜线，不能改用 AlwaysCook 的 /Game/ 规则。
					FString Rule = Dir.Path.StartsWith(TEXT("/")) ? Dir.Path : TEXT("/") + Dir.Path;
					FPaths::NormalizeFilename(Rule);
					if (Rule.Contains(TEXT(":")) || Rule.Contains(TEXT("..")) || Rule.Contains(TEXT("//")))
					{
						return Reject(Error, TEXT("UnmappedPath"), Dir.Path, TEXT("无效的 NeverCook 目录。"));
					}
					Out.Rules.NeverCookDirectories.AddUnique(MoveTemp(Rule));
				}
			}
			for (const FFilePath& Map : Settings.MapsToCook)
			{
				FString Name = Map.FilePath;
				FPaths::NormalizeFilename(Name);
				Name = FHotUpdatePackageHelper::NormalizeAssetPath(Name);
				if (!Name.IsEmpty())
				{
					if (!FPackageName::IsValidLongPackageName(Name, true))
					{
						return Reject(Error, TEXT("UnmappedPath"), Map.FilePath, TEXT("无效的 MapsToCook 包名。"));
					}
					Out.Rules.MapsToCook.AddUnique(Name);
					Out.PackageRoots.Add({ Name, { EOrigin::MapsToCook, Name } });
				}
			}
			// 旧 CollectAlwaysCookAssets 不因 bCookMapsOnly 跳过目录。
			for (const FDirectoryPath& Dir : Settings.DirectoriesToAlwaysCook)
			{
				if (Dir.Path.IsEmpty())
				{
					continue;
				}
				FString Rule = Dir.Path;
				FPaths::NormalizeDirectoryName(Rule);
				Rule = FHotUpdatePackageHelper::NormalizeAssetPath(Rule);
				FString Local;
				if (Rule.Contains(TEXT("..")) || Rule.Contains(TEXT(":")) || !FPackageName::TryConvertLongPackageNameToFilename(Rule, Local))
				{
					return Reject(Error, TEXT("UnmappedPath"), Dir.Path, TEXT("无效的 AlwaysCook 目录。"));
				}
				Out.Rules.AlwaysCookDirectories.AddUnique(Rule);
				TArray<FAssetData> Assets;
				if (Control.Cancelled() || !Registry->GetAssetsByPath(FName(*Rule), Assets, true))
				{
					return Reject(Error, TEXT("DirectoryReadFailed"), Rule, TEXT("无法完整读取 AlwaysCook 目录。"));
				}
				for (const FAssetData& Asset : Assets)
				{
					if (Control.Cancelled())
					{
						return false;
					}
					Out.PackageRoots.Add({ Asset.PackageName.ToString(), { EOrigin::AlwaysCook, Rule } });
				}
			}
			return true;
		}

		const FHotUpdateBuildRequest& Request;
		const TArray<FString>& AdditionalDirectories;
		IAssetRegistry* Registry = nullptr;
	};
}

FHotUpdateProjectInputs FHotUpdateProjectInputAdapter::Collect(const FHotUpdateBuildRequest& Request,
	const TArray<FString>& AdditionalDirectories, const FHotUpdateInputControl& Control)
{
	// 构造只保存参数引用，所有 UE 访问在 Core 的线程和取消检查之后。
	HotUpdateProjectInput::FProjectSource Source(Request, AdditionalDirectories);
	return FHotUpdateProjectInputCollector::Collect(Source, Control);
}
