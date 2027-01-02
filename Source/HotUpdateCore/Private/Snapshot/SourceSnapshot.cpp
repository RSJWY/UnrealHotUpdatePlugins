// Copyright czm. All Rights Reserved.

#include "Snapshot/SourceSnapshot.h"
#include "Algo/Unique.h"
#include "Assets/SourcePaths.h"
#include "Containers/StringConv.h"
#include "Misc/SecureHash.h"
#include "Serialization/VarInt.h"

namespace HotUpdateSnapshot
{
	// 使用显式字段顺序、变长整数和带字节长度的 UTF-8，不依赖本机 TCHAR、结构体布局或分隔符。
	struct FStableBytes
	{
		TArray<uint8> Data;

		void Number(int64 Value)
		{
			uint8 Encoded[9];
			const uint32 Length = WriteVarInt(Value, Encoded);
			Data.Append(Encoded, Length);
		}

		void Text(const FString& Value)
		{
			const FTCHARToUTF8 Encoded(*Value, Value.Len());
			Number(Encoded.Length());
			Data.Append(reinterpret_cast<const uint8*>(Encoded.Get()), Encoded.Length());
		}

		bool Paths(TArray<FString> Names, bool bMaps = false)
		{
			for (FString& Name : Names)
			{
				if (!(bMaps ? NormalizePackage(Name) : NormalizeDirectory(Name)))
				{
					return false;
				}
			}
			Names.Sort([](const FString& A, const FString& B) { return A.Compare(B, ESearchCase::CaseSensitive) < 0; });
			Names.SetNum(Algo::Unique(Names));
			Number(Names.Num());
			for (const auto& Name : Names)
			{
				Text(Name);
			}
			return true;
		}

		void Node(const FHotUpdateSourceNode& Source)
		{
			Text(Source.Key);
			Number(Source.bDependenciesComplete);
			Number(Source.DirectDependencies.Num());
			for (const auto& Dependency : Source.DirectDependencies)
			{
				Text(Dependency.TargetKey);
				Number(static_cast<uint8>(Dependency.Relation));
			}
		}
	};
}

FString FHotUpdateSourceSnapshot::ComputeScopeDigest(const FHotUpdateInputRules& Rules) const
{
	TArray<FString> ExplicitPackages;
	TArray<FString> ExplicitFiles;
	for (const auto& Entry : Entries)
	{
		const bool bPackage = Entry.Kind == EHotUpdateSourceKind::Package;
		if ((bPackage ? Rules.Assets : Rules.NonAssets) == EHotUpdateInputSource::Explicit
			&& Entry.SelectionReasons.ContainsByPredicate([](const FHotUpdateInputReason& Reason)
			{
				return Reason.Origin == EHotUpdateInputOrigin::Explicit;
			}))
		{
			(bPackage ? ExplicitPackages : ExplicitFiles).Add(Entry.Key);
		}
	}
	HotUpdateSnapshot::FStableBytes Bytes;
	Bytes.Number(1); // 规则编码版本
	Bytes.Number(static_cast<uint8>(Rules.Assets));
	Bytes.Number(static_cast<uint8>(Rules.NonAssets));
	Bytes.Number(Rules.bSkipEditorContent);
	Bytes.Number(Rules.bIncludeDependencies);
	if (!Bytes.Paths(Rules.MapsToCook, true) || !Bytes.Paths(Rules.AlwaysCookDirectories)
		|| !Bytes.Paths(Rules.StageAsUFSDirectories) || !Bytes.Paths(Rules.AdditionalDirectories)
		|| !Bytes.Paths(Rules.NeverCookDirectories) || !Bytes.Paths(MoveTemp(ExplicitPackages), true)
		|| !Bytes.Paths(MoveTemp(ExplicitFiles)))
	{
		return {};
	}
	return FSHA1::HashBuffer(Bytes.Data.GetData(), Bytes.Data.Num()).ToString().ToLower();
}

TArray<uint8> FHotUpdateSourceSnapshot::MakeStableSequence() const
{
	if (!IsComplete())
	{
		return {};
	}
	HotUpdateSnapshot::FStableBytes Bytes;
	Bytes.Number(1); // 比较序列版本
	Bytes.Text(Version);
	Bytes.Number(static_cast<int32>(Platform));
	Bytes.Number(static_cast<int32>(TextureFormat));
	Bytes.Number(static_cast<uint8>(AssetFormat));
	Bytes.Text(ScopeDigest);
	Bytes.Number(Entries.Num());
	for (const auto& Entry : Entries)
	{
		Bytes.Node(Entry);
		Bytes.Number(static_cast<uint8>(Entry.Kind));
		Bytes.Text(Entry.SourceHash);
		Bytes.Number(Entry.SourceBytes);
		Bytes.Text(Entry.ClassPath);
		Bytes.Number(Entry.bSelectionKnown);
		Bytes.Number(Entry.SelectionReasons.Num());
		for (const auto& Reason : Entry.SelectionReasons)
		{
			Bytes.Number(static_cast<uint8>(Reason.Origin));
			Bytes.Text(Reason.Rule);
		}
		Bytes.Number(Entry.Placement.PlannedChunk);
		Bytes.Number(Entry.Placement.VerifiedChunk);
	}
	Bytes.Number(TraversalOnly.Num());
	for (const auto& Source : TraversalOnly)
	{
		Bytes.Node(Source);
	}
	Bytes.Number(Exclusions.Num());
	for (const auto& Exclusion : Exclusions)
	{
		Bytes.Text(Exclusion.PackageName);
		Bytes.Number(static_cast<uint8>(Exclusion.Reason));
		Bytes.Text(Exclusion.Rule);
	}
	return MoveTemp(Bytes.Data);
}
