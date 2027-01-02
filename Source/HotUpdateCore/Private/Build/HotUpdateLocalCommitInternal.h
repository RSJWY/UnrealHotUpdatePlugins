// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateLocalCommit.h"
#include "Pipeline/HotUpdateBuildWorkspace.h"

namespace HotUpdateLocal
{
	using FDiagnostics = TArray<FHotUpdateDiagnostic>;
	using EKind = EHotUpdateBuildKind;
	using EPoint = EHotUpdateCommitPoint;
	using EFault = EHotUpdateCommitFault;

	bool Error(FDiagnostics& Out, FName Code, const FString& Key, const TCHAR* Message);

	struct FEntry
	{
		FString Relative;
		FString Id;
		int64 Size = -1; // 目录也参加归属核对，包括空目录。
		FString Hash;

		bool operator==(const FEntry& Other) const
		{
			return Relative.Equals(Other.Relative, ESearchCase::CaseSensitive)
				&& Id == Other.Id && Size == Other.Size && Hash == Other.Hash;
		}
	};

	struct FOutput
	{
		FString Root;
		FString Final;
		FString Stage;
		FString Holder; // 仅 UAT 需要独占的 -archivedirectory，UE 在其中使用平台名。
		FString ParentId;
		FString HolderId;
		FString Id;
		TArray<FEntry> Entries;
	};

	// 内容不可变；只用同目录、拒绝覆盖的改名推进阶段，避免重写或截断唯一恢复证据。
	enum class EPhase : uint8 { Publishing, Registering, Registered, RollingBack, Isolated, Done };

	struct FTransaction
	{
		FString Run;
		FString Version;
		EKind Kind = EKind::Base;
		EHotUpdateBuildPlatform Platform = EHotUpdateBuildPlatform::Windows;
		EHotUpdateBuildTextureFormat Texture = EHotUpdateBuildTextureFormat::Multi;
		FString Original;
		FString Candidate;
		TArray<FOutput> Outputs; // 先 Output，再独立基线。补丁共用一个目录。
		FString JournalDir;
		FString JournalDirId;
		FString JournalId;
		FString Digest;
		EPhase Phase = EPhase::Publishing;

		bool Registers() const { return Kind != EKind::Custom; }
		FString Journal() const;
		bool Resolve(const FHotUpdateBuildPaths& Paths, const FString& OutputRoot, FDiagnostics& Out);
	};

	bool Directory(const FString& Path, bool bCreate = false);
	bool ListDirectory(const FString& Path, TArray<FString>& Names);
	bool Missing(const FString& Path);
	FString Identity(const FString& Path, bool bDirectory, uint64* Volume = nullptr);
	bool RenameExclusive(const FString& From, const FString& To, const FString& Id, bool bDirectory);
	bool Stage(FTransaction& Tx, const FHotUpdateBuildPaths& Paths, FHotUpdateCommitSpace Space, FDiagnostics& Out);
	bool Capture(FOutput& Output, bool bFinal, bool bInitialize, FDiagnostics& Out);
	bool CheckAll(FTransaction& Tx, int32 FinalCount, FDiagnostics& Out);
	void ReleaseHolder(const FTransaction& Tx, FDiagnostics& Out);

	// 恢复只从记录读取请求身份和证据。路径按当前项目重新推导，文件集合从磁盘重建并整表比对。
	bool LoadPending(const FHotUpdateBuildPaths& Paths, FHotUpdateBuildWorkspace& Workspace,
		FTransaction& Tx, int32& FinalCount, FDiagnostics& Out);
	bool SavePending(FTransaction& Tx, FDiagnostics& Out);
	bool VerifyJournal(const FTransaction& Tx, FDiagnostics& Out);
	bool Advance(FTransaction& Tx, EPhase Next, FDiagnostics& Out);
}

struct FHotUpdateLocalCommitState
{
	HotUpdateLocal::FTransaction Tx;
	FHotUpdateRegistrySnapshot Original;
	FHotUpdateRegistryCandidate Candidate;
	FHotUpdateBuildArtifacts Artifacts;
	bool bStaging = false;
	bool bPrepared = false;
	bool bAttempted = false;
#if WITH_DEV_AUTOMATION_TESTS
	TFunction<EHotUpdateCommitFault(EHotUpdateCommitPoint, int32)> Hook;
#endif
	EHotUpdateCommitFault Checkpoint(EHotUpdateCommitPoint Point, int32 Index, TArray<FHotUpdateDiagnostic>& Out) const;
};
