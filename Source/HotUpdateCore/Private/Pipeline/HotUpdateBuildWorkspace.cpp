// Copyright czm. All Rights Reserved.

#include "Pipeline/HotUpdateBuildWorkspace.h"

#include "Containers/StringConv.h"
#include "HAL/FileManager.h"
#include "HAL/UnrealMemory.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Paths/HotUpdateBuildPaths.h"
#include <filesystem>

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#else
#include "HAL/PlatformMutex.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace HotUpdateWorkspace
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

	// 输出目录可以尚未创建。解析已存在的父目录和链接，再归一化未创建的尾部。
	static FString LockKey(const FString& Path)
	{
		std::error_code Error;
		const auto Canonical = fs::weakly_canonical(Native(FPaths::ConvertRelativePathToFull(Path)), Error);
		if (Error || Canonical.empty()) return {};
#if PLATFORM_WINDOWS
		FString Key(Canonical.c_str());
#else
		FString Key(UTF8_TO_TCHAR(Canonical.c_str()));
#endif
		FPaths::NormalizeDirectoryName(Key);
#if !PLATFORM_LINUX
		Key.ToLowerInline();
#endif
		return TEXT("HotUpdateBuild-") + FMD5::HashBytes(reinterpret_cast<const uint8*>(*Key), Key.Len() * sizeof(TCHAR));
	}

	static bool ErrorAt(TArray<FHotUpdateDiagnostic>& Diagnostics, FName Code, FName Step,
		const FString& Path, const TCHAR* Message)
	{
		Diagnostics.Add({ Code, EHotUpdateDiagnosticSeverity::Error, Step, Path, Message,
			TEXT("核对路径、占用和文件归属，保留未知文件。") });
		return false;
	}

	static const TCHAR* Minimal = TEXT("MinimalPackageConfig.json");
	static const TCHAR* Identity = TEXT("HotUpdateBasePackage.json");

	static bool IsPlain(const FString& Path, fs::file_type Type)
	{
#if PLATFORM_WINDOWS
		// symlink_status 不能识别所有 Windows 重解析点。
		const auto Attributes = ::GetFileAttributesW(*Path);
		if (Attributes == INVALID_FILE_ATTRIBUTES || (Attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
#endif
		std::error_code Error;
		return fs::symlink_status(Native(Path), Error).type() == Type;
	}

	static bool Matches(const FString& Path, const FString& Expected)
	{
		FString Actual;
		return IsPlain(Path, fs::file_type::regular) && FFileHelper::LoadFileToString(Actual, *Path)
			&& Actual.Equals(Expected, ESearchCase::CaseSensitive);
	}
}

// 整轮持有创建时的目录实体，避免换名后旧身份被复用。重新打开原路径时不跟随链接。
struct FHotUpdateBuildWorkspace::FDirectoryHandle
{
	FDirectoryHandle(const FDirectoryHandle&) = delete;
	FDirectoryHandle& operator=(const FDirectoryHandle&) = delete;

#if PLATFORM_WINDOWS
	explicit FDirectoryHandle(const FString& Path)
		: Handle(::CreateFileW(*Path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr))
	{
		FILE_ATTRIBUTE_TAG_INFO Attributes{};
		bValid = Handle != INVALID_HANDLE_VALUE
			&& ::GetFileInformationByHandleEx(Handle, FileAttributeTagInfo, &Attributes, sizeof(Attributes))
			&& (Attributes.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY
			&& ::GetFileInformationByHandleEx(Handle, FileIdInfo, &Id, sizeof(Id));
	}
	~FDirectoryHandle() { if (Handle != INVALID_HANDLE_VALUE) ::CloseHandle(Handle); }
	bool SameAs(const FDirectoryHandle& Other) const
	{
		return bValid && Other.bValid && Id.VolumeSerialNumber == Other.Id.VolumeSerialNumber
			&& FMemory::Memcmp(&Id.FileId, &Other.Id.FileId, sizeof(Id.FileId)) == 0;
	}
	void* Handle;
	FILE_ID_INFO Id{};
#else
	explicit FDirectoryHandle(const FString& Path)
		: Descriptor(::open(HotUpdateWorkspace::Native(Path).c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC))
	{
		bValid = Descriptor >= 0 && ::fstat(Descriptor, &Id) == 0 && S_ISDIR(Id.st_mode);
	}
	~FDirectoryHandle() { if (Descriptor >= 0) ::close(Descriptor); }
	bool SameAs(const FDirectoryHandle& Other) const
	{
		return bValid && Other.bValid && Id.st_dev == Other.Id.st_dev && Id.st_ino == Other.Id.st_ino;
	}
	int Descriptor;
	struct stat Id{};
#endif
	bool bValid = false;
};

bool FHotUpdateBuildWorkspace::OwnsWork() const
{
	return WorkHandle && WorkHandle->SameAs(FDirectoryHandle(Work))
		&& HotUpdateWorkspace::Matches(Work / TEXT(".owner"), FPaths::GetCleanFilename(Work));
}

struct FHotUpdateBuildWorkspace::FLock
{
#if PLATFORM_WINDOWS
	// 只使用命名对象的创建原子性。不能用由 GT 持有、却可能在 Worker 释放的线程互斥量。
	explicit FLock(const FString& Key)
	{
		const FString Name = TEXT("Global\\") + Key;
		Handle = ::CreateEventW(nullptr, true, false, *Name);
		if (Handle && ::GetLastError() == ERROR_ALREADY_EXISTS)
		{
			::CloseHandle(Handle);
			Handle = nullptr;
			bBusy = true;
		}
	}
	~FLock() { if (Handle) ::CloseHandle(Handle); }
	bool IsValid() const { return Handle != nullptr; }
	void* Handle = nullptr;
	bool bBusy = false;
#else
	explicit FLock(const FString& Key) : Mutex(Key), bBusy(!Mutex.IsValid()) {}
	bool IsValid() const { return Mutex.IsValid(); }
	UE::FPlatformSystemWideMutex Mutex;
	bool bBusy;
#endif
};

FHotUpdateBuildWorkspace::FHotUpdateBuildWorkspace(FString ProjectRoot)
	: Project(MoveTemp(ProjectRoot))
{
}

FHotUpdateBuildWorkspace::~FHotUpdateBuildWorkspace()
{
	// 手动分段的调用者丢弃未推进到终态的对象时也不能遗留写权。
	TArray<FHotUpdateDiagnostic> Unobserved;
	Release(Unobserved);
}

bool FHotUpdateBuildWorkspace::HasWriteAccess(const FHotUpdateBuildContext& Context) const
{
	return !Locks.IsEmpty() && Context.ResolvedPaths.WorkingDirectory == Work
		&& FPaths::GetCleanFilename(Work) == Context.RunId.ToString(EGuidFormats::Digits) && OwnsWork();
}

bool FHotUpdateBuildWorkspace::LockOutput(const FString& Path, TArray<FHotUpdateDiagnostic>& Diagnostics)
{
	return Take(Path, TEXT("OutputLock"), Diagnostics);
}

bool FHotUpdateBuildWorkspace::Take(const FString& Path, FName Step, TArray<FHotUpdateDiagnostic>& Diagnostics)
{
	using namespace HotUpdateWorkspace;
	const FString Key = LockKey(Path);
	if (Key.IsEmpty()) return ErrorAt(Diagnostics, TEXT("InvalidLockPath"), Step, Path, TEXT("无法解析写入路径。"));
	if (HeldKeys.Contains(Key)) return true;
	auto Lock = MakeUnique<FLock>(Key);
	if (!Lock->IsValid())
	{
		return Lock->bBusy ? ErrorAt(Diagnostics, TEXT("Busy"), Step, Path, TEXT("项目或输出目录正被占用。"))
			: ErrorAt(Diagnostics, TEXT("LockFailed"), Step, Path, TEXT("无法取得操作系统写锁。"));
	}
	Locks.Add(MoveTemp(Lock));
	HeldKeys.Add(Key);
	return true;
}

bool FHotUpdateBuildWorkspace::Acquire(FHotUpdateBuildContext& Context, TArray<FHotUpdateDiagnostic>& Diagnostics)
{
	using namespace HotUpdateWorkspace;
	if (Project.IsEmpty() || !FPaths::DirectoryExists(Project))
	{
		return ErrorAt(Diagnostics, TEXT("InvalidProjectRoot"), TEXT("Workspace"), Project, TEXT("未提供有效项目目录。"));
	}
	Project = FPaths::ConvertRelativePathToFull(Project);
	FPaths::NormalizeDirectoryName(Project);
	const FHotUpdateBuildPaths Paths(Project / TEXT("Saved"));
	if (!Take(Project, TEXT("ProjectLock"), Diagnostics)) return false;
	const auto& Request = *Context.Request;
	FString Output = Request.OutputRoot;
	if (Output.IsEmpty())
	{
		switch (Request.Kind)
		{
		case EHotUpdateBuildKind::Base: Output = Paths.GetBaseBuildRootDir(); break;
		case EHotUpdateBuildKind::Custom: Output = Paths.GetCustomPackagesRootDir(); break;
		default: Output = Paths.GetVersionsRootDir(); break;
		}
	}
	if (!LockOutput(Output, Diagnostics)) return false;

	for (const TCHAR* Name : { Minimal, Identity })
	{
		const FString Path = Project / TEXT("Intermediate") / Name;
		std::error_code Error;
		if (fs::symlink_status(Native(Path), Error).type() != fs::file_type::not_found)
		{
			return ErrorAt(Diagnostics, TEXT("IntermediateConflict"), TEXT("Workspace"), Path,
				TEXT("共享配置已存在或无法确认其归属，禁止复用或覆盖。"));
		}
	}
	const FString Parent = Paths.GetBuildRootDir() / TEXT("Temp");
	const FString Candidate = Parent / Context.RunId.ToString(EGuidFormats::Digits);
	std::error_code Error;
	if (!IFileManager::Get().MakeDirectory(*Parent, true) || !fs::create_directory(Native(Candidate), Error))
	{
		return ErrorAt(Diagnostics, TEXT("WorkspaceCreateFailed"), TEXT("Workspace"), Candidate, TEXT("未能独占创建工作目录。"));
	}
	Work = Candidate;
	WorkHandle = MakeUnique<FDirectoryHandle>(Work);
	if (!WorkHandle->bValid || !FFileHelper::SaveStringToFile(FPaths::GetCleanFilename(Work), *(Work / TEXT(".owner")))
		|| !OwnsWork())
	{
		return ErrorAt(Diagnostics, TEXT("WorkspaceCreateFailed"), TEXT("Workspace"), Work, TEXT("无法保存或确认工作目录归属。"));
	}
	Context.ResolvedPaths.WorkingDirectory = Work;
	return true;
}

bool FHotUpdateBuildContext::WriteIntermediate(EHotUpdateIntermediate File, const FString& Json,
	TArray<FHotUpdateDiagnostic>& Diagnostics)
{
	return Workspace ? Workspace->Write(File, Json, Diagnostics)
		: HotUpdateWorkspace::ErrorAt(Diagnostics, TEXT("NoWriteAccess"), TEXT("Workspace"), {}, TEXT("本轮没有写权。"));
}

bool FHotUpdateBuildWorkspace::Write(EHotUpdateIntermediate File, const FString& Json,
	TArray<FHotUpdateDiagnostic>& Diagnostics)
{
	using namespace HotUpdateWorkspace;
	const TCHAR* Name = File == EHotUpdateIntermediate::MinimalPackageConfig ? Minimal :
		File == EHotUpdateIntermediate::BasePackage ? Identity : nullptr;
	if (!Name || Json.IsEmpty())
	{
		return ErrorAt(Diagnostics, TEXT("InvalidIntermediate"), TEXT("Workspace"), {}, TEXT("共享配置类型或内容无效。"));
	}
	const FString Dir = Project / TEXT("Intermediate");
	const FString Target = Dir / Name;
	// 先在私有目录写完，再原子创建共享名。禁止先判断存在再打开写入（UE 写接口会截断旧文件）。
	const FString Source = Work / FGuid::NewGuid().ToString(EGuidFormats::Digits);
	if (!OwnsWork() || !IFileManager::Get().MakeDirectory(*Dir, true) || !IsPlain(Dir, fs::file_type::directory)
		|| !FFileHelper::SaveStringToFile(Json, *Source, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)
		|| !OwnsWork() || !IsPlain(Source, fs::file_type::regular))
	{
		return ErrorAt(Diagnostics, TEXT("IntermediateWriteFailed"), TEXT("Workspace"), Target, TEXT("目录归属不明或共享配置暂存失败。"));
	}
	std::error_code Error;
	fs::create_hard_link(Native(Source), Native(Target), Error);
	if (Error)
	{
		return ErrorAt(Diagnostics, TEXT("IntermediateWriteFailed"), TEXT("Workspace"), Target,
			TEXT("共享文件已存在或文件系统不支持同卷硬链接。"));
	}
	Published.Add({ Target, Source, Json });
	return true;
}

void FHotUpdateBuildWorkspace::Release(TArray<FHotUpdateDiagnostic>& Diagnostics)
{
	using namespace HotUpdateWorkspace;
	while (!Published.IsEmpty())
	{
		const FSharedFile Item = Published.Pop();
		std::error_code Error;
		const auto Target = Native(Item.Path);
		const auto Status = fs::symlink_status(Target, Error);
		if (Status.type() == fs::file_type::not_found) continue;
		if (!OwnsWork() || !IsPlain(FPaths::GetPath(Item.Path), fs::file_type::directory)
			|| !fs::is_regular_file(Status) || !IsPlain(Item.Source, fs::file_type::regular)
			|| !fs::equivalent(Target, Native(Item.Source), Error)
			|| !Matches(Item.Path, Item.Json) || !fs::remove(Target, Error))
		{
			ErrorAt(Diagnostics, TEXT("IntermediateCleanupFailed"), TEXT("Cleanup"), Item.Path,
				TEXT("共享文件被替换、内容已变或无法删除，已保留现场。"));
		}
	}
	if (!Work.IsEmpty())
	{
		std::error_code Error;
		const auto Dir = Native(Work);
		const bool bOwned = OwnsWork();
		if (bOwned) fs::remove_all(Dir, Error);
		if (!bOwned || Error)
		{
			ErrorAt(Diagnostics, TEXT("WorkspaceCleanupFailed"), TEXT("Cleanup"), Work,
				TEXT("工作目录归属不明或清理失败。"));
		}
		WorkHandle.Reset();
		Work.Reset();
	}
	while (!Locks.IsEmpty()) Locks.RemoveAt(Locks.Num() - 1);
	HeldKeys.Reset();
}
