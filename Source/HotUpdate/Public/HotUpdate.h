// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"
#include "Misc/Paths.h"

// 运行时日志通过 AdvancedLoggingSystem (ALS) 输出（LogALS 通道、ALS 文件日志与游戏内 Logs Viewer）。
// 日志级别过滤仍可通过 log 命令（空格分隔）或 ini 的 [Core.Log] 节调整：
// log LogHotUpdate off - 关闭所有日志
// log LogHotUpdate Warning - 只输出警告和错误
// log LogHotUpdate All - 输出所有日志（包括详细调试信息）
// 游戏内 Logs Viewer：默认快捷键 Ctrl+Shift+L，或控制台命令 alslogs
DECLARE_LOG_CATEGORY_EXTERN(LogHotUpdate, Verbose, All);

namespace HotUpdateLog
{
	HOTUPDATE_API void Write(ELogVerbosity::Type Verbosity, const UObject* Context, const FString& SourceID, const FString& Message);
}

#define HOTUPDATE_LOG_SOURCE_ID (FString(FPaths::GetCleanFilename(__FILE__)) + TEXT(":") + FString::FromInt(__LINE__))

// Context 传 UObject 指针（如 this）可让 ALS 记录调用者并写入文件日志/Logs Viewer；静态函数或纯 C++ 类中传 nullptr。
#define HU_LOG(Context, Verbosity, ...) \
	do \
	{ \
		if (UE_LOG_ACTIVE(LogHotUpdate, Verbosity)) \
		{ \
			::HotUpdateLog::Write( \
				ELogVerbosity::Verbosity, \
				static_cast<const UObject*>(Context), \
				HOTUPDATE_LOG_SOURCE_ID, \
				FString::Printf(__VA_ARGS__)); \
		} \
	} while (false)

// 公共头文件包含
#include "Core/HotUpdateTypes.h"
#include "Core/HotUpdateSettings.h"
#include "Core/HotUpdateManager.h"