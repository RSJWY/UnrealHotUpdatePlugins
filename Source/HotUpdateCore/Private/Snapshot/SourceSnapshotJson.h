// Copyright czm. All Rights Reserved.

#pragma once

#include "Snapshot/SourceSnapshotReader.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

namespace HotUpdateSnapshotJson
{
	using FObject = TSharedPtr<FJsonObject>;
	using FArray = TArray<TSharedPtr<FJsonValue>>;

	bool Load(const FString& Path, FObject& Out, FString* RawHash = nullptr);
	bool Parse(const FString& Text, FObject& Out);
	bool IsDigest(const FString& Value);
	bool IsPortablePath(const FString& Path);

	// UE 的 TryGetString / TryGetNumber 可在布尔、数字和字符串之间转换。这里先检查 JSON 类型。
	inline bool String(const FJsonObject& Object, const TCHAR* Field, FString& Out)
	{
		return Object.HasTypedField<EJson::String>(Field) && Object.TryGetStringField(Field, Out);
	}

	bool Integer(const FJsonObject& Object, const TCHAR* Field, int64& Out);
	bool Integer(const FJsonObject& Object, const TCHAR* Field, int32& Out, int32 Minimum = 0, int32 Maximum = MAX_int32);

	inline const FJsonObject* AsObject(const TSharedPtr<FJsonValue>& Value)
	{
		return Value && Value->Type == EJson::Object ? Value->AsObject().Get() : nullptr;
	}

	/** 仅在整个扩展通过校验后替换历史快照；失败不修改任何主清单事实。 */
	void ReadExtension(const FString& FileManifestPath, FHotUpdateSnapshotReadResult& Result);
}
