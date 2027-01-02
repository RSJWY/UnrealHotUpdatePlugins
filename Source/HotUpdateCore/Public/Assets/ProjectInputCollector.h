// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildOutcome.h"
#include "Templates/Function.h"

enum class EHotUpdateInputOrigin : uint8
{
	MapsToCook, AlwaysCook, StageAsUFS, AdditionalDirectory, Explicit, Collected
};

struct FHotUpdateInputReason
{
	EHotUpdateInputOrigin Origin;
	FString Rule; // 地图名或设置中的目录。手选文件不把本机路径写进原因。

	bool operator==(const FHotUpdateInputReason&) const = default;
};

enum class EHotUpdateInputPackageKind : uint8 { Regular, NonFile, External };

/** 单包的直接查询。空的依赖数组本身不能区分叶节点和查询失败。 */
struct FHotUpdatePackageFacts
{
	FString LocalSourcePath;
	FString ClassPath;
	TArray<FString> HardDependencies;
	TArray<FString> SoftDependencies;
	EHotUpdateInputPackageKind Kind = EHotUpdateInputPackageKind::Regular;
	bool bDependenciesComplete = false;
	bool bDirty = false;
};

struct FHotUpdateInputPackage : FHotUpdatePackageFacts
{
	FString PackageName;
	TArray<FHotUpdateInputReason> RootReasons;

	/** 依赖扩展项没有直接根原因。父关系保存在每个引用方的直接查询中。 */
	bool IsRoot() const { return !RootReasons.IsEmpty(); }
};

struct FHotUpdateInputFile
{
	FString LocalSourcePath;
	TArray<FHotUpdateInputReason> RootReasons;
};

enum class EHotUpdateInputExclusion : uint8 { NeverCook, EditorContent, NonFile, External };

struct FHotUpdateExcludedInput
{
	FString PackageName;
	EHotUpdateInputExclusion Reason;
	FString Rule;
};

enum class EHotUpdateInputStatus : uint8
{
	Incomplete, WrongThread, RegistryUnavailable, RegistryTimedOut, Cancelled, Empty, UFSOnly, Ready
};

/** 与枚举结果独立的有效规则。仅用虚拟包/目录名，手选与已收集文件由来源标记区分。 */
struct FHotUpdateInputRules
{
	TArray<FString> MapsToCook;
	TArray<FString> AlwaysCookDirectories;
	TArray<FString> StageAsUFSDirectories;
	TArray<FString> AdditionalDirectories;
	TArray<FString> NeverCookDirectories;
	EHotUpdateInputSource Assets = EHotUpdateInputSource::Uncollected;
	EHotUpdateInputSource NonAssets = EHotUpdateInputSource::Uncollected;
	bool bSkipEditorContent = false;
	bool bIncludeDependencies = true;

	bool operator==(const FHotUpdateInputRules&) const = default;
};

/** 仅值类型，离开游戏线程后无需再访问采集源。路径与挂载只用于本机读盘。 */
struct FHotUpdateProjectInputs
{
	EHotUpdateInputStatus Status = EHotUpdateInputStatus::Incomplete;
	FHotUpdateInputRules Rules;
	TMap<FString, FString> Mounts; // /Game/、/Engine/、/PluginName/ → 实际 Content 目录
	TArray<FHotUpdateInputPackage> Packages;
	TArray<FHotUpdateInputFile> UFSFiles;
	TArray<FHotUpdateExcludedInput> Exclusions;
	// 旧逻辑递归经过外部对象，但不把仅由引用发现的外部包加入打包集合。
	TArray<FHotUpdateInputPackage> TraversalOnly;
	TArray<FHotUpdateDiagnostic> Diagnostics;

	static bool IsCompleteStatus(EHotUpdateInputStatus InStatus)
	{
		return InStatus == EHotUpdateInputStatus::Ready || InStatus == EHotUpdateInputStatus::UFSOnly
			|| InStatus == EHotUpdateInputStatus::Empty;
	}

	bool IsComplete() const { return IsCompleteStatus(Status); }
};

struct FHotUpdateInputControl
{
	double RegistryTimeoutSeconds = 60.0;
	TFunction<bool()> IsCancelled;

	bool Cancelled() const { return IsCancelled && IsCancelled(); }
};

struct FHotUpdateInputCandidate
{
	FString Path;
	FHotUpdateInputReason Reason;
};

/** 直接候选，未经排除、合并或扩展。包用长包名，UFS 用本机文件路径。 */
struct FHotUpdateInputSelection
{
	FHotUpdateInputRules Rules;
	TMap<FString, FString> Mounts;
	TArray<FHotUpdateInputCandidate> PackageRoots;
	TArray<FHotUpdateInputCandidate> UFSFiles;
};

enum class EHotUpdateInputRegistryState : uint8 { Unavailable, Gathering, Ready };
enum class EHotUpdateInputRegistryStep : uint8 { Begin, Tick, Check };

/** 仅由采集器在游戏线程调用。Begin 至多一次，Tick 推进等待，Check 只复核不重启。 */
class IHotUpdateProjectInputSource
{
public:
	virtual ~IHotUpdateProjectInputSource() = default;
	virtual EHotUpdateInputRegistryState RegistryStep(EHotUpdateInputRegistryStep Step) = 0;
	virtual bool ReadSelection(FHotUpdateInputSelection& Out, const FHotUpdateInputControl& Control,
		FHotUpdateDiagnostic& Error) = 0;
	virtual FHotUpdatePackageFacts ReadPackage(const FString& Name) = 0;
};

class HOTUPDATECORE_API FHotUpdateProjectInputCollector
{
public:
	static FHotUpdateProjectInputs Collect(IHotUpdateProjectInputSource& Source, const FHotUpdateInputControl& Control = {});
};
