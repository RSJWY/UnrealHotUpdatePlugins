// Copyright czm. All Rights Reserved.

#include "Snapshot/SourceFileReader.h"
#include "Async/ParallelFor.h"
#include "CoreGlobals.h"
#include "HAL/FileManager.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Core/HotUpdateFileUtils.h"
#include "Misc/SecureHash.h"
#include "Serialization/Archive.h"
#include "Templates/UniquePtr.h"

namespace HotUpdateSnapshot
{
	FFileStatData FSourceFileReader::Stat(const FString& Path)
	{
		return IFileManager::Get().GetStatData(*Path);
	}

	FString FSourceFileReader::Hash(const FString& Path, const FHotUpdateSnapshotControl& Control)
	{
		// CalculateFileHash 的 Serialize 失败路径通过 HU_LOG 读取 ALS 的 UObject 设置。
		if (Control.MaxConcurrency == 1 && IsInGameThread())
		{
			return UHotUpdateFileUtils::CalculateFileHash(Path);
		}

		// 并行批次（包括调用方参与的任务）和后台串行均用相同分块、SHA-1 及纯十六进制转换。
		TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*Path));
		if (!Reader || Reader->IsError() || Reader->TotalSize() < 0)
		{
			return {};
		}
		constexpr int32 ChunkSize = 1024 * 1024;
		int64 Remaining = Reader->TotalSize();
		TArray<uint8> Buffer;
		Buffer.SetNumUninitialized(static_cast<int32>(FMath::Min<int64>(Remaining, ChunkSize)));
		FSHA1 State;
		while (Remaining > 0)
		{
			if (Control.Cancelled())
			{
				return {};
			}
			const int64 Count = FMath::Min<int64>(Remaining, ChunkSize);
			Reader->Serialize(Buffer.GetData(), Count);
			if (Reader->IsError())
			{
				return {};
			}
			State.Update(Buffer.GetData(), Count);
			Remaining -= Count;
		}
		if (!Reader->Close())
		{
			return {};
		}
		const FSHAHash Digest = State.Finalize();
		return UHotUpdateFileUtils::BytesToHex(Digest.Hash, FSHA1::DigestSize);
	}

	struct FReadError
	{
		FName Code;
		const TCHAR* Message = nullptr;
	};

	static FReadError ReadStable(FSourceFileReader& Files, FHotUpdateSourceEntry& Entry, const FHotUpdateSnapshotControl& Control)
	{
		for (int32 Attempt = 0; Attempt < 2; ++Attempt)
		{
			if (Control.Cancelled())
			{
				return { TEXT("Cancelled"), TEXT("文件读取已取消。") };
			}
			const auto Before = Files.Stat(Entry.LocalSourcePath);
			if (!Before.bIsValid || Before.bIsDirectory || Before.FileSize < 0)
			{
				return { TEXT("FileStatFailed"), TEXT("无法读取源文件信息或文件大小无效。") };
			}
			FString Hash = Files.Hash(Entry.LocalSourcePath, Control);
			if (Control.Cancelled())
			{
				return { TEXT("Cancelled"), TEXT("文件读取已取消。") };
			}
			if (Hash.IsEmpty())
			{
				return { TEXT("FileHashFailed"), TEXT("源文件读取失败，未取得哈希。") };
			}
			const auto After = Files.Stat(Entry.LocalSourcePath);
			if (!After.bIsValid || After.bIsDirectory || After.FileSize < 0)
			{
				return { TEXT("FileStatFailed"), TEXT("无法复核源文件信息或文件大小无效。") };
			}
			if (Before.FileSize != After.FileSize || Before.ModificationTime != After.ModificationTime
				|| Before.CreationTime != After.CreationTime)
			{
				continue;
			}
			Entry.SourceBytes = After.FileSize;
			Entry.SourceHash = MoveTemp(Hash);
			return {};
		}
		return { TEXT("SourceChanged"), TEXT("读取期间源文件发生变化，重试一次后仍不稳定。") };
	}

	bool FSourceFileReader::ReadFiles(FHotUpdateSourceSnapshot& Out, const FHotUpdateSnapshotControl& Control)
	{
		constexpr int32 MaxBatch = 8;
		const int32 Limit = FMath::Clamp(Control.MaxConcurrency, 1, MaxBatch);
		for (int32 Start = 0; Start < Out.Entries.Num();)
		{
			if (Cancelled(Out, Control))
			{
				return false;
			}
			// 在排序后的固定槽位写入；批次全部返回后，调用线程按键报告问题。
			const int32 Count = FMath::Min(Limit, Out.Entries.Num() - Start);
			FReadError Errors[MaxBatch];
			ParallelFor(Count, [&](int32 Index)
			{
				Errors[Index] = ReadStable(*this, Out.Entries[Start + Index], Control);
			}, EParallelForFlags::Unbalanced | EParallelForFlags::BackgroundPriority);

			bool bFailed = false;
			for (int32 Index = 0; Index < Count; ++Index)
			{
				const FReadError& Error = Errors[Index];
				if (!Error.Code.IsNone())
				{
					Fail(Out, Error.Code, Out.Entries[Start + Index].Key, Error.Message);
					bFailed = true;
				}
			}
			if (bFailed || Cancelled(Out, Control))
			{
				return false;
			}
			Start += Count;
		}
		return true;
	}
}
