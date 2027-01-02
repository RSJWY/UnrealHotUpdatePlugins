// Copyright czm. All Rights Reserved.

#include "Build/HotUpdateLocalCommitInternal.h"

#include "Containers/StringConv.h"
#include "Core/HotUpdateTypes.h"
#include "HAL/FileManager.h"
#include "HAL/UnrealMemory.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Serialization/Archive.h"
#include "Snapshot/SourceSnapshotJson.h"
#include <filesystem>

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#else
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#if PLATFORM_LINUX
#include <sys/syscall.h>
#endif
#endif

namespace HotUpdateLocal
{
	namespace fs = std::filesystem;

	static fs::path Native(const FString& Path)
	{
#if PLATFORM_WINDOWS
		return fs::path(*Path);
#else
		return fs::path(TCHAR_TO_UTF8(*Path));
#endif
	}

	static FString StringPath(const fs::path& Path)
	{
#if PLATFORM_WINDOWS
		return FString(Path.c_str());
#else
		return FString(UTF8_TO_TCHAR(Path.c_str()));
#endif
	}

	bool Missing(const FString& Path)
	{
		std::error_code Ec;
		return fs::symlink_status(Native(Path), Ec).type() == fs::file_type::not_found
			&& (!Ec || Ec == std::errc::no_such_file_or_directory);
	}

	bool ListDirectory(const FString& Path, TArray<FString>& Names)
	{
		std::error_code Ec;
		for (fs::directory_iterator It(Native(Path), Ec), End; !Ec && It != End; It.increment(Ec))
		{
			Names.Add(StringPath(It->path().filename()));
		}
		return !Ec;
	}

	// 逐级检查已有分量，禁止先 create_directories 再检查（会经中间的链接在别处创建目录）。
	bool Directory(const FString& Path, bool bCreate)
	{
		const fs::path Full = Native(Path);
		if (!Full.is_absolute() || Full == Full.root_path()) return false;
#if PLATFORM_WINDOWS
		if (Full.root_name().native().size() != 2) return false; // 本地卷，不接受 UNC 和设备路径
#endif
		auto Current = Full.root_path();
		for (const auto& Part : Full.relative_path())
		{
			const FString Name = StringPath(Part);
			if (!HotUpdateSnapshotJson::IsPortablePath(Name)) return false;
			Current /= Part;
			std::error_code Ec;
			if (bCreate && Missing(StringPath(Current)) && !fs::create_directory(Current, Ec)) return false;
			if (fs::symlink_status(Current, Ec).type() != fs::file_type::directory || Ec) return false;
#if PLATFORM_WINDOWS
			const auto Attributes = ::GetFileAttributesW(Current.c_str());
			if (Attributes == INVALID_FILE_ATTRIBUTES || (Attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
#endif
		}
		return true;
	}

#if PLATFORM_WINDOWS
	static FString HandleId(HANDLE Handle, bool bDirectory, uint64* Volume)
	{
		BY_HANDLE_FILE_INFORMATION Info{};
		FILE_ID_INFO Id{};
		if (!::GetFileInformationByHandle(Handle, &Info)
			|| (Info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
			|| bool(Info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != bDirectory
			|| (!bDirectory && Info.nNumberOfLinks != 1)
			|| !::GetFileInformationByHandleEx(Handle, FileIdInfo, &Id, sizeof(Id))) return {};
		if (Volume) *Volume = Id.VolumeSerialNumber;
		return BytesToHex(reinterpret_cast<const uint8*>(&Id), sizeof(Id))
			+ BytesToHex(reinterpret_cast<const uint8*>(&Info.ftCreationTime), sizeof(Info.ftCreationTime));
	}
#endif

	FString Identity(const FString& Path, bool bDirectory, uint64* Volume)
	{
#if PLATFORM_WINDOWS
		const auto Handle = ::CreateFileW(*Path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (Handle == INVALID_HANDLE_VALUE) return {};
		const FString Id = HandleId(Handle, bDirectory, Volume);
		::CloseHandle(Handle);
		return Id;
#else
		struct stat Info{};
		if (::lstat(Native(Path).c_str(), &Info) != 0
			|| (bDirectory ? !S_ISDIR(Info.st_mode) : (!S_ISREG(Info.st_mode) || Info.st_nlink != 1))) return {};
		if (Volume) *Volume = Info.st_dev;
		return LexToString(uint64(Info.st_dev)) + TEXT(":") + LexToString(uint64(Info.st_ino));
#endif
	}

	bool RenameExclusive(const FString& From, const FString& To, const FString& Id, bool bDirectory)
	{
		if (Id.IsEmpty() || !Directory(FPaths::GetPath(From)) || !Directory(FPaths::GetPath(To)) || !Missing(To)) return false;
		// std::filesystem::rename 在 POSIX 会替换空目录；IFileManager::Move 也可能先删目标。
		// 不支持 no-replace 的系统宁可失败，绝不退化为复制或覆盖。
#if PLATFORM_WINDOWS
		const auto Handle = ::CreateFileW(*From, DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
			nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (Handle == INVALID_HANDLE_VALUE) return false;
		const FString Target = To.Replace(TEXT("/"), TEXT("\\"));
		const int32 Bytes = Target.Len() * sizeof(WCHAR);
		TArray<uint8> Storage;
		Storage.SetNumZeroed(sizeof(FILE_RENAME_INFO) + Bytes);
		auto* Rename = reinterpret_cast<FILE_RENAME_INFO*>(Storage.GetData());
		Rename->FileNameLength = Bytes;
		FMemory::Memcpy(Rename->FileName, *Target, Bytes);
		const bool bMoved = Id == HandleId(Handle, bDirectory, nullptr)
			&& ::SetFileInformationByHandle(Handle, FileRenameInfo, Rename, Storage.Num());
		::CloseHandle(Handle);
		return bMoved;
#elif PLATFORM_LINUX && defined(SYS_renameat2)
		constexpr unsigned int NoReplace = 1; // RENAME_NOREPLACE
		return Identity(From, bDirectory) == Id
			&& ::syscall(SYS_renameat2, AT_FDCWD, Native(From).c_str(), AT_FDCWD, Native(To).c_str(), NoReplace) == 0;
#elif PLATFORM_MAC
		return Identity(From, bDirectory) == Id && ::renamex_np(Native(From).c_str(), Native(To).c_str(), RENAME_EXCL) == 0;
#else
		return false;
#endif
	}

	static bool Writable(const FString& Dir)
	{
		const FString Probe = Dir / (FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp"));
#if PLATFORM_WINDOWS
		const auto Handle = ::CreateFileW(*Probe, GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
			FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
		return Handle != INVALID_HANDLE_VALUE && ::CloseHandle(Handle) && Missing(Probe);
#else
		const auto File = Native(Probe);
		const int Handle = ::open(File.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (Handle < 0) return false;
		struct stat Id{}, Actual{};
		const bool bRemoved = ::fstat(Handle, &Id) == 0 && ::lstat(File.c_str(), &Actual) == 0
			&& Id.st_dev == Actual.st_dev && Id.st_ino == Actual.st_ino && ::unlink(File.c_str()) == 0;
		return ::close(Handle) == 0 && bRemoved;
#endif
	}

	static bool Within(const FString& Candidate, const FString& Dir)
	{
		return Candidate == Dir || Candidate.StartsWith(Dir + TEXT("/"));
	}

	bool FTransaction::Resolve(const FHotUpdateBuildPaths& Paths, const FString& OutputRoot, FDiagnostics& Out)
	{
		if (Kind > EKind::Custom || Platform < EHotUpdateBuildPlatform::Windows || Platform > EHotUpdateBuildPlatform::Linux
			|| Texture < EHotUpdateBuildTextureFormat::ETC2 || Texture > EHotUpdateBuildTextureFormat::Multi
			|| !HotUpdateSnapshotJson::IsPortablePath(Version) || Version.Contains(TEXT("/"))
			|| (Registers() && !FHotUpdateVersionInfo::FromString(Version).bIsValid))
		{
			return Error(Out, TEXT("InvalidCommitTarget"), Version, TEXT("提交版本、类型、平台或纹理无效。"));
		}
		const FString Build = Paths.GetBuildRootDir();
		JournalDir = Build / TEXT("LocalCommits");
		const auto Add = [&](FString Root, bool bArchive)
		{
			FOutput& Item = Outputs.AddDefaulted_GetRef();
			Item.Root = FPaths::ConvertRelativePathToFull(Root);
			FPaths::NormalizeDirectoryName(Item.Root);
			Item.Final = Paths.GetVersionDir(Version, Platform, Texture, Item.Root);
			Item.Stage = FPaths::GetPath(Item.Final) / (TEXT(".hu-stage-") + Run);
			if (bArchive)
			{
				Item.Holder = Item.Stage;
				Item.Stage /= FPaths::GetCleanFilename(Item.Final);
			}
		};
		FString Primary = OutputRoot;
		if (Primary.IsEmpty())
		{
			Primary = Kind == EKind::Base ? Paths.GetBaseBuildRootDir()
				: Kind == EKind::Custom ? Paths.GetCustomPackagesRootDir() : Paths.GetVersionsRootDir();
		}
		Add(Primary, Kind == EKind::Base);
		if (Kind == EKind::Base) Add(Paths.GetVersionsRootDir(), false);
		const FString Saved = FPaths::GetPath(Build);
		const auto& First = Outputs[0];
		if (Within(First.Final, JournalDir) || Within(First.Final, Build / TEXT("Temp"))
			|| Within(First.Final, Saved / TEXT("HotUpdate")) || Within(First.Final, FPaths::GetPath(Saved) / TEXT("Intermediate"))
			|| Within(First.Final, Build / TEXT("VersionRegistry.json"))
			|| (Kind == EKind::Base && (Within(First.Final, Outputs[1].Final) || Within(Outputs[1].Final, First.Final))))
		{
			return Error(Out, TEXT("InvalidCommitTarget"), Primary, TEXT("输出与受保护的目录或独立基线重叠。"));
		}
		return true;
	}

	static bool ExclusiveDirectory(const FString& Path, FString& Id, uint64 Volume)
	{
		std::error_code Ec;
		if (!fs::create_directory(Native(Path), Ec) || Ec) return false;
		uint64 Actual = 0;
		Id = Identity(Path, true, &Actual);
		return !Id.IsEmpty() && Volume == Actual && Writable(Path) && fs::is_empty(Native(Path), Ec) && !Ec
			&& Identity(Path, true) == Id;
	}

	static bool CheckTarget(const FTransaction& Tx, const FOutput& Item, const FHotUpdateBuildPaths& Paths, FDiagnostics& Out)
	{
		// 无表目录也按数字版本和平台判重，禁止通过补零或切换 Android 纹理绕过。
		TArray<FString> Versions;
		if (Tx.Registers())
		{
			const auto Key = FHotUpdateVersionInfo::FromString(Tx.Version);
			if (!ListDirectory(Item.Root, Versions))
				return Error(Out, TEXT("CommitNotWritable"), Item.Root, TEXT("无法完整检查同版本输出。"));
			Versions.RemoveAll([&](const auto& Name)
			{
				const auto Version = FHotUpdateVersionInfo::FromString(Name);
				return !Version.bIsValid || !(Version == Key);
			});
		}
		Versions.AddUnique(Tx.Version);
		for (const auto& Version : Versions)
		{
			if (!Directory(Item.Root / Version))
				return Error(Out, TEXT("CommitNotWritable"), Item.Root / Version, TEXT("版本目录无效或存在重定向。"));
			for (int32 Format = 0; Format <= int32(EHotUpdateBuildTextureFormat::Multi); ++Format)
			{
				const FString Existing = Paths.GetVersionDir(Version, Tx.Platform, EHotUpdateBuildTextureFormat(Format), Item.Root);
				if (!Missing(Existing)) return Error(Out, TEXT("TargetExists"), Existing, TEXT("该版本和平台已有目标，禁止覆盖。"));
				if (Tx.Platform != EHotUpdateBuildPlatform::Android) break;
			}
		}
		return true;
	}

	bool Stage(FTransaction& Tx, const FHotUpdateBuildPaths& Paths, FHotUpdateCommitSpace Space, FDiagnostics& Out)
	{
		TMap<uint64, uint64> Reserved;
		auto CheckSpace = [&](const FString& Dir, uint64 Volume, uint64 Bytes)
		{
			uint64& Total = Reserved.FindOrAdd(Volume);
			std::error_code Ec;
			const auto Free = fs::space(Native(Dir), Ec).available;
			if (Ec || Free == MAX_uint64 || Total > Free || Bytes > Free - Total)
			{
				return Error(Out, TEXT("InsufficientSpace"), Dir, TEXT("无法确认可用空间或同卷输出的合计空间不足。"));
			}
			Total += Bytes;
			return true;
		};
		uint64 Volume = 0;
		if (!Directory(Tx.JournalDir, true) || !Writable(Tx.JournalDir)
			|| (Tx.Registers() && !Writable(Paths.GetBuildRootDir()))
			|| (Tx.JournalDirId = Identity(Tx.JournalDir, true, &Volume)).IsEmpty())
		{
			return Error(Out, TEXT("CommitNotWritable"), Tx.JournalDir, TEXT("无法安全写入提交记录或本地表所在目录。"));
		}
		if (!CheckSpace(Tx.JournalDir, Volume, 1024 * 1024)) return false;
		for (int32 I = 0; I < Tx.Outputs.Num(); ++I)
		{
			auto& Item = Tx.Outputs[I];
			const FString Parent = FPaths::GetPath(Item.Final);
			if (!Directory(Parent, true) || (Item.ParentId = Identity(Parent, true, &Volume)).IsEmpty())
			{
				return Error(Out, TEXT("CommitNotWritable"), Parent, TEXT("输出目录不可写，或存在重定向。"));
			}
			if (!CheckTarget(Tx, Item, Paths, Out)) return false;
			if (!CheckSpace(Parent, Volume, FMath::Max<uint64>(1, I ? Space.BaseVersionBytes : Space.OutputBytes))) return false;
		}
		for (auto& Item : Tx.Outputs)
		{
			const FString Parent = FPaths::GetPath(Item.Final);
			if (!Directory(Parent) || Identity(Parent, true, &Volume) != Item.ParentId
				|| (!Item.Holder.IsEmpty() && !ExclusiveDirectory(Item.Holder, Item.HolderId, Volume))
				|| !ExclusiveDirectory(Item.Stage, Item.Id, Volume))
			{
				return Error(Out, TEXT("StageCreateFailed"), Item.Stage, TEXT("无法独占创建同卷空暂存目录，已保留冲突项。"));
			}
		}
		return true;
	}

	static bool ReadFileEntry(const FString& Path, FEntry& Entry, TArray<uint8>& Buffer)
	{
		Entry.Id = Identity(Path, false);
		if (Entry.Id.IsEmpty()) return false;
		std::error_code Ec;
		const auto File = Native(Path);
		const auto Time = fs::last_write_time(File, Ec);
		if (Ec) return false;
		TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*Path, FILEREAD_Silent));
		if (!Reader || Reader->IsError() || (Entry.Size = Reader->TotalSize()) < 0) return false;
		FSHA1 Hash;
		for (int64 Left = Entry.Size; Left > 0;)
		{
			const int32 Count = int32(FMath::Min<int64>(Buffer.Num(), Left));
			Reader->Serialize(Buffer.GetData(), Count);
			if (Reader->IsError()) return false;
			Hash.Update(Buffer.GetData(), Count);
			Left -= Count;
		}
		Entry.Hash = Hash.Finalize().ToString().ToLower();
		return Reader->Close() && Identity(Path, false) == Entry.Id && fs::file_size(File, Ec) == uint64(Entry.Size)
			&& !Ec && fs::last_write_time(File, Ec) == Time && !Ec;
	}

	// 不跟随重解析点，不把外部文件的硬链接当成本轮独占的输出。
	static bool Enumerate(const FString& Path, const FString& Relative, TArray<FEntry>& Entries, TArray<uint8>& Buffer)
	{
		std::error_code Ec;
		for (fs::directory_iterator It(Native(Path), Ec), End; !Ec && It != End; It.increment(Ec))
		{
			const FString Name = StringPath(It->path().filename());
			if (!HotUpdateSnapshotJson::IsPortablePath(Name)) return false;
			const FString Child = Path / Name;
			FEntry Entry;
			Entry.Relative = Relative.IsEmpty() ? Name : Relative / Name;
			const auto Type = It->symlink_status(Ec).type();
			if (Ec) return false;
			if (Type == fs::file_type::directory)
			{
				Entry.Id = Identity(Child, true);
				if (Entry.Id.IsEmpty() || !Enumerate(Child, Entry.Relative, Entries, Buffer)
					|| Identity(Child, true) != Entry.Id) return false;
			}
			else if (Type != fs::file_type::regular || !ReadFileEntry(Child, Entry, Buffer)) return false;
			Entries.Add(MoveTemp(Entry));
		}
		return !Ec;
	}

	static bool Owned(const FOutput& Item, bool bFinal)
	{
		const FString Parent = FPaths::GetPath(Item.Final);
		if (!Directory(Parent) || Item.ParentId.IsEmpty() || Identity(Parent, true) != Item.ParentId) return false;
		if (!Item.Holder.IsEmpty())
		{
			if (Item.HolderId.IsEmpty() || Identity(Item.Holder, true) != Item.HolderId) return false;
			std::error_code Ec;
			fs::directory_iterator It(Native(Item.Holder), Ec), End;
			if (!bFinal)
			{
				if (Ec || It == End || It->path().filename() != Native(Item.Stage).filename()) return false;
				It.increment(Ec);
			}
			if (Ec || It != End) return false;
		}
		return !Item.Id.IsEmpty() && Identity(bFinal ? Item.Final : Item.Stage, true) == Item.Id
			&& Missing(bFinal ? Item.Stage : Item.Final);
	}

	bool Capture(FOutput& Item, bool bFinal, bool bInitialize, FDiagnostics& Out)
	{
		const FString& Dir = bFinal ? Item.Final : Item.Stage;
		TArray<FEntry> Entries;
		TArray<uint8> Buffer;
		Buffer.SetNumUninitialized(1024 * 1024);
		if (!Owned(Item, bFinal) || !Enumerate(Dir, {}, Entries, Buffer) || !Owned(Item, bFinal)
			|| !Entries.ContainsByPredicate([](const FEntry& Entry) { return Entry.Size >= 0; }))
		{
			return Error(Out, TEXT("CommitOwnershipUnknown"), Dir, TEXT("目录被替换、归属不明或无法完整读取文件。"));
		}
		Entries.Sort([](const FEntry& A, const FEntry& B) { return A.Relative.Compare(B.Relative, ESearchCase::CaseSensitive) < 0; });
		if (bInitialize) Item.Entries = MoveTemp(Entries);
		else if (Item.Entries != Entries)
		{
			return Error(Out, TEXT("CommitFilesChanged"), Dir, TEXT("暂存或正式文件的成员、身份、大小或内容已变化。"));
		}
		return true;
	}

	bool CheckAll(FTransaction& Tx, int32 FinalCount, FDiagnostics& Out)
	{
		for (int32 I = 0; I < Tx.Outputs.Num(); ++I)
		{
			if (!Capture(Tx.Outputs[I], I < FinalCount, false, Out)) return false;
		}
		return true;
	}

	void ReleaseHolder(const FTransaction& Tx, FDiagnostics& Out)
	{
		const FOutput& First = Tx.Outputs[0];
		if (!First.Holder.IsEmpty() && (!Owned(First, true) || !IFileManager::Get().DeleteDirectory(*First.Holder, false, false)))
		{
			Out.Add({ TEXT("StageRetained"), EHotUpdateDiagnosticSeverity::Warning, TEXT("LocalCommit"), First.Holder,
				TEXT("已提交，未能确认并移除空的 UAT 暂存父目录。"), TEXT("保留现场，人工核对目录归属。") });
		}
	}
}
