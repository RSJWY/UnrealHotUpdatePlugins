// Copyright czm. All Rights Reserved.

#include "HotUpdate.h"
#include "Modules/ModuleManager.h"
#include "ALS_Globals.h"
#include "ALS_Settings.h"

// 日志分类定义（保留用于级别过滤，实际日志输出经由 ALS）
DEFINE_LOG_CATEGORY(LogHotUpdate);

namespace HotUpdateLog
{
	static ELogSeverity ToALSSeverity(ELogVerbosity::Type Verbosity)
	{
		if (Verbosity == ELogVerbosity::Fatal || Verbosity == ELogVerbosity::Error)
		{
			return ELogSeverity::Error;
		}
		if (Verbosity == ELogVerbosity::Warning)
		{
			return ELogSeverity::Warning;
		}
		return ELogSeverity::Info;
	}

	void Write(ELogVerbosity::Type Verbosity, const UObject* Context, const FString& SourceID, const FString& Message)
	{
		const ELogSeverity Severity = ToALSSeverity(Verbosity);
		const EPrintPreset Preset = Severity == ELogSeverity::Error
			? EPrintPreset::LogError
			: (Severity == ELogSeverity::Warning ? EPrintPreset::LogWarn : EPrintPreset::LogInfo);

		// 引擎退出阶段 ALS 的 DeveloperSettings 可能已销毁，不能再通过 ALS 输出。
		if (!UALS_Settings::Get())
		{
			if (Severity == ELogSeverity::Error)
			{
				UE_LOG(LogHotUpdate, Error, TEXT("%s"), *Message);
			}
			else if (Severity == ELogSeverity::Warning)
			{
				UE_LOG(LogHotUpdate, Warning, TEXT("%s"), *Message);
			}
			else
			{
				UE_LOG(LogHotUpdate, Log, TEXT("%s"), *Message);
			}
			return;
		}

		// 使用 ALS 预设输出（默认 LogOnly）；文件日志开关由 ALS 设置控制。
		FPrintConfig Config = UALS_Settings::GetConfigFromPreset(Preset);
		Config.LogSeverity = Severity;
		UALS_Globals::PrintALSCPP(Config, Context, SourceID, Message);
	}
}

#define LOCTEXT_NAMESPACE "FHotUpdateModule"

class FHotUpdateModule : public FDefaultGameModuleImpl
{
public:
	virtual void StartupModule() override
	{
		HU_LOG(nullptr, Log, TEXT("HotUpdate module started"));
	}

	virtual void ShutdownModule() override
	{
		// 退出时不访问 ALS；此时其配置对象可能已随其他模块销毁。
		UE_LOG(LogHotUpdate, Log, TEXT("HotUpdate module shutdown"));
	}
};

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FHotUpdateModule, HotUpdate)