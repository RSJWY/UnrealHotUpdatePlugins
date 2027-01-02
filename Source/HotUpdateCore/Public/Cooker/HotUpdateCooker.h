// Copyright czm. All Rights Reserved.

#pragma once

#include "Planning/PatchPlan.h"
#include "Misc/Timespan.h"

/** 本机工具输入，不进发布清单。ProjectFile 和 EngineDir 为绝对路径。 */
struct HOTUPDATECORE_API FHotUpdateCookEnvironment
{
	FString ProjectFile;
	FString EngineDir;
	FString EngineVersion;
	FString BuildOptionsDigest; // 项目文件和项目 Config 之外的有效 Cook 设置摘要

	static FHotUpdateCookEnvironment Current();
};

/** 全量与 Skip 也必须给出需核对的包。依赖可参 Cook，入包仍只按计划的 PackagesToPack。 */
struct HOTUPDATECORE_API FHotUpdateCookRequest
{
	EHotUpdatePatchCookMode Mode = EHotUpdatePatchCookMode::None;
	EHotUpdateBuildPlatform Platform = EHotUpdateBuildPlatform::Windows;
	EHotUpdateBuildTextureFormat TextureFormat = EHotUpdateBuildTextureFormat::Multi;
	EHotUpdateBuildContainerMode Format = EHotUpdateBuildContainerMode::Pak;
	// 每个包需要 Key（长包名）和 LocalSourcePath（绝对 .uasset/.umap）；已有源摘要时逐件比对。
	TArray<FHotUpdateSourceEntry> Packages;
	TArray<FString> RequiredCookOutputs; // 主文件由源后缀确定；可额外指定已知必需的伴随文件
	FString CookInputDigest; // 补丁直接使用 Plan.CookInputDigest；手选包可留空，仍核对实际源、依赖和设置

	static bool FromPatch(const FHotUpdatePatchPlan& Plan, const FHotUpdateSourceSnapshot& Snapshot,
		FHotUpdateCookRequest& Out);
};

/** 参数仅交给进程，不能写入报告或日志。 */
struct FHotUpdateNativeCommand
{
	FString Executable;
	FString Arguments;
	FString OutputDirectory;
};

struct FHotUpdateNativeToolResult
{
	bool bLaunched = false;
	int32 ExitCode = INDEX_NONE;
	FTimespan Duration = FTimespan::Zero();
	FString Log; // 仅含脱敏后的诊断摘要
	FString OutputDirectory;

	bool Succeeded() const { return bLaunched && ExitCode == 0; }
};

struct FHotUpdateCookFile
{
	FString Key; // /Game/Foo.uasset、/Game/Foo.m.ubulk 或 IoStore 元数据名
	FString RelativePath; // 相对 Tool.OutputDirectory
	int64 Size = 0;
	FString Hash;
	int64 WriteTime = 0; // 本机原生精度；不进入发布清单
};

struct FHotUpdateCookResult
{
	bool bSuccess = false;
	FHotUpdateNativeToolResult Tool; // None / Skip 不启动工具
	TArray<FHotUpdateDiagnostic> Diagnostics;
	TArray<FHotUpdateCookFile> Files; // 包括本机实际存在的可选伴随
	FHotUpdatePatchChecks Checks; // 只填已核实的计划 Cook 项；输出目录归属另由提交步骤检查
};

/** 同步、只消费冻结值和磁盘文件；写任务由外层持有 04 的排他权。 */
class HOTUPDATECORE_API FHotUpdateCooker
{
public:
	// 测试可替换进程边界。返回是否启动；返回前须等待进程退出，不能留存回调。
	using FRunTool = TFunction<bool(const FHotUpdateNativeCommand&, int32&, TFunctionRef<void(const FString&)>)>;

	static FString GetPatchCookedPlatformDir(const FHotUpdateBuildPaths& Paths, EHotUpdateBuildPlatform Platform,
		EHotUpdateBuildTextureFormat Texture, EHotUpdateBuildContainerMode Format);
	static FString GetCachePath(const FHotUpdateCookEnvironment& Env, const FHotUpdateCookRequest& Request);
	static FHotUpdateNativeToolResult CompileProject(const FHotUpdateCookEnvironment& Env,
		EHotUpdateBuildPlatform Platform, const FRunTool& Run = {});
	static FHotUpdateCookResult Cook(const FHotUpdateCookEnvironment& Env, const FHotUpdateCookRequest& Request,
		const FRunTool& Run = {}, const FHotUpdateSnapshotControl& Control = {});
	/** 提交前或 Skip 使用：只读重验来源、全部产物和本机缓存，不调用工具。 */
	static FHotUpdateCookResult ValidateCookOutputs(const FHotUpdateCookEnvironment& Env,
		const FHotUpdateCookRequest& Request, const FHotUpdateSnapshotControl& Control = {});

	/** 仅兼容旧入口在差异计算前显式发起的全量 Cook。无目标清单，不能给 Skip 签发缓存。 */
	static FHotUpdateCookResult CookAll(const FHotUpdateCookEnvironment& Env, EHotUpdateBuildPlatform Platform,
		EHotUpdateBuildContainerMode Format, const FRunTool& Run = {});
};
