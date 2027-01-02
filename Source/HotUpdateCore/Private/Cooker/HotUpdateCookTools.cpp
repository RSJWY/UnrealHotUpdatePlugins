// Copyright czm. All Rights Reserved.

#include "Cooker/HotUpdateCooker.h"
#include "Cooker/HotUpdateCookerInternal.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/EngineVersion.h"
#include "Misc/MonitoredProcess.h"
#include "Misc/Paths.h"

namespace HotUpdateCook
{
	// 直接启动进程，不经 cmd/sh。绝对路径规范化为 /；不接受引号、换行或嵌入的 NUL。
	static bool SafePath(const FString& Path)
	{
		if (Path.IsEmpty() || FPaths::IsRelative(Path)) return false;
		for (const TCHAR Ch : Path)
		{
			if (Ch < TEXT(' ') || Ch == TEXT('"')) return false;
		}
		return true;
	}

	bool ValidEnvironment(const FHotUpdateCookEnvironment& Env)
	{
		return SafePath(Env.ProjectFile) && Env.ProjectFile.EndsWith(TEXT(".uproject"))
			&& !FPaths::GetBaseFilename(Env.ProjectFile).IsEmpty() && SafePath(Env.EngineDir)
			&& !Env.EngineVersion.TrimStartAndEnd().IsEmpty();
	}

	bool ValidTarget(EPlatform Platform, ETexture Texture, EFormat Format)
	{
		return Platform >= EPlatform::Windows && Platform <= EPlatform::Linux
			&& Texture >= ETexture::ETC2 && Texture <= ETexture::Multi
			&& (Format == EFormat::Pak || Format == EFormat::IoStore);
	}

	static FString EditorExecutable(const FString& EngineDir)
	{
#if PLATFORM_WINDOWS
		return EngineDir / TEXT("Binaries/Win64/UnrealEditor-Cmd.exe");
#elif PLATFORM_MAC
		return EngineDir / TEXT("Binaries/Mac/UnrealEditor-Cmd");
#elif PLATFORM_LINUX
		const FString Editor = EngineDir / TEXT("Binaries/Linux/UnrealEditor");
		return FPaths::FileExists(Editor) ? Editor : Editor + TEXT("-Cmd");
#else
		return {};
#endif
	}

	static bool Launch(const FHotUpdateNativeCommand& Command, int32& ExitCode, TFunctionRef<void(const FString&)> Log)
	{
		FMonitoredProcess Process(Command.Executable, Command.Arguments, true);
		Process.OnOutput().BindLambda([&Log](const FString& Line) { Log(Line); });
		if (!Process.Launch()) return false;
		// Cook 可能仍有子进程写共享目录。即使上层请求取消也等待退出，不能抢先释放工作区。
		while (Process.Update()) FPlatformProcess::Sleep(0.05f);
		ExitCode = Process.GetReturnCode();
		return true;
	}

	static FHotUpdateNativeToolResult Execute(const TCHAR* Tool, const FHotUpdateNativeCommand& Command,
		const FHotUpdateCooker::FRunTool& Run)
	{
		FHotUpdateNativeToolResult Result;
		Result.OutputDirectory = Command.OutputDirectory;
		int32 Lines = 0;
		int32 Warnings = 0;
		int32 Errors = 0;
		// 原始工具行可能含路径、环境变量和密钥。只记录固定字段，绝不转发原文。
		auto Log = [&](const FString& Line)
		{
			++Lines;
			if (Line.Contains(TEXT("Error:"))) ++Errors;
			if (Line.Contains(TEXT("Warning:"))) ++Warnings;
		};
		const double Start = FPlatformTime::Seconds();
		Result.bLaunched = !Command.Executable.IsEmpty() && (Run
			? Run(Command, Result.ExitCode, Log) : Launch(Command, Result.ExitCode, Log));
		if (!Result.bLaunched) Result.ExitCode = INDEX_NONE;
		Result.Duration = FTimespan::FromSeconds(FPlatformTime::Seconds() - Start);
		Result.Log = FString::Printf(TEXT("%s launched=%d exit=%d seconds=%.3f lines=%d warnings=%d errors=%d"),
			Tool, Result.bLaunched ? 1 : 0, Result.ExitCode, Result.Duration.GetTotalSeconds(), Lines, Warnings, Errors);
		return Result;
	}

	FHotUpdateNativeToolResult RunCook(const FHotUpdateCookEnvironment& Env, const FHotUpdateCookRequest& Request,
		const FString& OutputDirectory, const FHotUpdateCooker::FRunTool& Run)
	{
		FHotUpdateNativeCommand Command;
		Command.Executable = EditorExecutable(Env.EngineDir);
		Command.OutputDirectory = OutputDirectory;
		Command.Arguments = FString::Printf(TEXT("\"%s\" -run=cook -targetplatform=%s"), *Env.ProjectFile,
			*FHotUpdateBuildPaths::GetPlatformDirName(Request.Platform, Request.TextureFormat));
		if (Request.Mode == ECook::Incremental)
		{
			if (Request.Packages.IsEmpty()) return {};
			TArray<FString> Names;
			for (const auto& Package : Request.Packages) Names.Add(Package.Key);
			Command.Arguments += TEXT(" -PACKAGE=") + FString::Join(Names, TEXT("+")) + TEXT(" -cooksinglepackage");
		}
		else if (Request.Mode != ECook::Full) return {};
		Command.Arguments += TEXT(" -NullRHI -unattended -NoSound");
		if (Request.Format == EFormat::IoStore)
		{
			Command.Arguments += FString::Printf(TEXT(" -OutputDir=\"%s\""
				" -ini:Game:[/Script/UnrealEd.ProjectPackagingSettings]:bUseIoStore=True"
				" -ini:Game:[/Script/UnrealEd.ProjectPackagingSettings]:bUseZenStore=False"
				" -ini:Game:[/Script/UnrealEd.ProjectPackagingSettings]:bShareMaterialShaderCode=False"), *OutputDirectory);
		}
		return Execute(TEXT("Cook"), Command, Run);
	}
}

FHotUpdateCookEnvironment FHotUpdateCookEnvironment::Current()
{
	FHotUpdateCookEnvironment Env;
	Env.ProjectFile = FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath());
	Env.EngineDir = FPaths::ConvertRelativePathToFull(FPaths::EngineDir());
	Env.EngineVersion = FEngineVersion::Current().ToString();
	return Env;
}

FString FHotUpdateCooker::GetPatchCookedPlatformDir(const FHotUpdateBuildPaths& Paths, EHotUpdateBuildPlatform Platform,
	EHotUpdateBuildTextureFormat Texture, EHotUpdateBuildContainerMode Format)
{
	if (!HotUpdateCook::ValidTarget(Platform, Texture, Format)) return {};
	return Format == EHotUpdateBuildContainerMode::IoStore
		? Paths.GetIoStoreCookRootDir() / FHotUpdateBuildPaths::GetPlatformDirName(Platform, Texture)
		: Paths.GetCookedPlatformDir(Platform, Texture);
}

FHotUpdateNativeToolResult FHotUpdateCooker::CompileProject(const FHotUpdateCookEnvironment& Env,
	EHotUpdateBuildPlatform Platform, const FRunTool& Run)
{
	if (!HotUpdateCook::ValidEnvironment(Env) || !HotUpdateCook::ValidTarget(Platform,
		EHotUpdateBuildTextureFormat::Multi, EHotUpdateBuildContainerMode::Pak))
	{
		FHotUpdateNativeToolResult Result;
		Result.Log = TEXT("UBT: invalid project, engine or target platform");
		return Result;
	}
	FHotUpdateNativeCommand Command;
	const FString Target = FHotUpdateBuildPaths::GetUATPlatformName(Platform);
	Command.OutputDirectory = FPaths::GetPath(Env.ProjectFile) / TEXT("Binaries") / Target;
	const FString Ubt = Env.EngineDir / TEXT("Binaries/DotNET/UnrealBuildTool/UnrealBuildTool.dll");
#if PLATFORM_WINDOWS
	Command.Executable = TEXT("dotnet.exe");
#elif PLATFORM_MAC
	Command.Executable = TEXT("/usr/bin/env");
	Command.Arguments = TEXT("dotnet ");
#else
	Command.Executable = TEXT("dotnet");
#endif
	Command.Arguments += FString::Printf(TEXT("\"%s\" \"%s\" %s Development -project=\"%s\""),
		*Ubt, *FPaths::GetBaseFilename(Env.ProjectFile), *Target, *Env.ProjectFile);
	return HotUpdateCook::Execute(TEXT("UBT"), Command, Run);
}
