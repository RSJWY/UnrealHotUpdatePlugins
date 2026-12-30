// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Misc/ConfigCacheIni.h"

/**
 * 热更新工具各子面板的“上次设置”持久化辅助。
 * 统一存放在 EditorPerProjectUserSettings.ini（按用户、按项目隔离），与项目配置无关的个人输入不进 Default*.ini。
 */
namespace HotUpdatePanelState
{
	inline bool LoadString(const TCHAR* Section, const TCHAR* Key, FString& InOutValue)
	{
		return GConfig && GConfig->GetString(Section, Key, InOutValue, GEditorPerProjectIni);
	}

	inline void SaveString(const TCHAR* Section, const TCHAR* Key, const FString& Value)
	{
		if (GConfig)
		{
			GConfig->SetString(Section, Key, *Value, GEditorPerProjectIni);
		}
	}

	inline bool LoadBool(const TCHAR* Section, const TCHAR* Key, bool& InOutValue)
	{
		return GConfig && GConfig->GetBool(Section, Key, InOutValue, GEditorPerProjectIni);
	}

	inline void SaveBool(const TCHAR* Section, const TCHAR* Key, bool Value)
	{
		if (GConfig)
		{
			GConfig->SetBool(Section, Key, Value, GEditorPerProjectIni);
		}
	}

	inline bool LoadInt(const TCHAR* Section, const TCHAR* Key, int32& InOutValue)
	{
		return GConfig && GConfig->GetInt(Section, Key, InOutValue, GEditorPerProjectIni);
	}

	inline void SaveInt(const TCHAR* Section, const TCHAR* Key, int32 Value)
	{
		if (GConfig)
		{
			GConfig->SetInt(Section, Key, Value, GEditorPerProjectIni);
		}
	}

	inline bool LoadStringArray(const TCHAR* Section, const TCHAR* Key, TArray<FString>& InOutValues)
	{
		if (!GConfig)
		{
			return false;
		}
		TArray<FString> Loaded;
		if (!GConfig->GetArray(Section, Key, Loaded, GEditorPerProjectIni))
		{
			return false;
		}
		InOutValues = MoveTemp(Loaded);
		return true;
	}

	inline void SaveStringArray(const TCHAR* Section, const TCHAR* Key, const TArray<FString>& Values)
	{
		if (GConfig)
		{
			GConfig->SetArray(Section, Key, Values, GEditorPerProjectIni);
		}
	}

	inline void Flush()
	{
		if (GConfig)
		{
			GConfig->Flush(false, GEditorPerProjectIni);
		}
	}

	/**
	 * 在 OptionsSource 原数组中找回值相同的选项指针。
	 * SComboBox 按 TSharedPtr 实例身份匹配选中项，不能直接 MakeShareable 新对象回填。
	 */
	template <typename T>
	TSharedPtr<T> FindMatchingOption(const TArray<TSharedPtr<T>>& Options, const T& Value)
	{
		for (const TSharedPtr<T>& Option : Options)
		{
			if (Option.IsValid() && *Option == Value)
			{
				return Option;
			}
		}
		return nullptr;
	}
}
