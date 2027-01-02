// Copyright czm. All Rights Reserved.

#include "Snapshot/SourceSnapshotJson.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Char.h"
#include "Misc/FileHelper.h"
#include "Misc/SecureHash.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace HotUpdateSnapshotJson
{
	static bool HasControlCharacters(const FString& Value)
	{
		for (const TCHAR C : Value)
		{
			if (C < 32)
			{
				return true;
			}
		}
		return false;
	}

	bool Parse(const FString& Text, FObject& Out)
	{
		// DOM 会用后一个值覆盖同名字段。先在 token 层按对象检查（包括转义后相同的键）。
		const auto Reader = TJsonReaderFactory<>::Create(Text);
		struct FScope
		{
			bool bObject = false;
			TSet<FString> Fields;
		};
		TArray<FScope> Scopes;
		EJsonNotation Token;
		while (Reader->ReadNext(Token))
		{
			if (Token == EJsonNotation::Error || (Token == EJsonNotation::Number && !FMath::IsFinite(Reader->GetValueAsNumber()))
				|| (Token == EJsonNotation::String && HasControlCharacters(Reader->GetValueAsString())))
			{
				return false;
			}
			const FString& Name = Reader->GetIdentifier();
			if (Token == EJsonNotation::ObjectEnd || Token == EJsonNotation::ArrayEnd)
			{
				if (Scopes.IsEmpty() || !Name.IsEmpty() || Scopes.Last().bObject != (Token == EJsonNotation::ObjectEnd))
				{
					return false;
				}
				Scopes.Pop(EAllowShrinking::No);
				continue;
			}
			if (!Scopes.IsEmpty() && Scopes.Last().bObject)
			{
				auto& Fields = Scopes.Last().Fields;
				if (Name.IsEmpty() || HasControlCharacters(Name) || Fields.Contains(Name))
				{
					return false;
				}
				Fields.Add(Name);
			}
			if (Token == EJsonNotation::ObjectStart || Token == EJsonNotation::ArrayStart)
			{
				if (Scopes.Num() >= 64)
				{
					return false;
				}
				Scopes.AddDefaulted_GetRef().bObject = Token == EJsonNotation::ObjectStart;
			}
		}
		return Scopes.IsEmpty() && Reader->GetErrorMessage().IsEmpty()
			&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Out, FJsonSerializer::EFlags::StoreNumbersAsStrings)
			&& Out.IsValid();
	}

	bool Load(const FString& Path, FObject& Out, FString* RawHash)
	{
		TArray<uint8> Bytes;
		if (!FFileHelper::LoadFileToArray(Bytes, *Path, FILEREAD_Silent) || Bytes.IsEmpty())
		{
			return false;
		}
		// 解析和绑定必须使用同一次读取，保留 BOM、换行和空白的差异。
		if (RawHash)
		{
			*RawHash = FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num()).ToString().ToLower();
		}
		FString Text;
		FFileHelper::BufferToString(Text, Bytes.GetData(), Bytes.Num());
		return Parse(Text, Out);
	}

	bool IsDigest(const FString& Value)
	{
		if (Value.Len() != FSHA1::DigestSize * 2)
		{
			return false;
		}
		for (const TCHAR C : Value)
		{
			if (!FChar::IsHexDigit(C))
			{
				return false;
			}
		}
		return true;
	}

	bool IsPortablePath(const FString& Path)
	{
		// 禁止以点或空格结尾的分量，包括 . 和 ..，不折叠后再检查。
		if (Path.IsEmpty() || Path.EndsWith(TEXT("/")) || Path.EndsWith(TEXT(".")) || Path.Contains(TEXT("//"))
			|| Path.Contains(TEXT(" /")) || Path.Contains(TEXT("./")) || Path.TrimStartAndEnd() != Path)
		{
			return false;
		}
		for (const TCHAR C : Path)
		{
			if (C < 32 || C == ':' || C == '\\' || C == '*' || C == '?' || C == '"' || C == '<' || C == '>' || C == '|')
			{
				return false;
			}
		}
		// Unix 的本地路径也以 / 开头，不能仅过滤盘符和 UNC。
		for (const TCHAR* LocalRoot : { TEXT("/Users/"), TEXT("/home/"), TEXT("/tmp/"), TEXT("/var/"), TEXT("/mnt/"),
			TEXT("/Volumes/"), TEXT("/private/"), TEXT("/root/"), TEXT("/etc/"), TEXT("/usr/"), TEXT("/opt/"), TEXT("/media/") })
		{
			if (Path.StartsWith(LocalRoot))
			{
				return false;
			}
		}
		return true;
	}

	static bool ReadInteger(const FJsonObject& Object, const TCHAR* Field, int64& Out, int64 Minimum, int64 Maximum)
	{
		// StoreNumbersAsStrings 保留数字原文和 EJson::Number；不先经过 double 舍入或截断。
		FString Token;
		if (!Object.HasTypedField<EJson::Number>(Field) || !Object.TryGetStringField(Field, Token)
			|| Token.IsEmpty() || Token.Len() > 16)
		{
			return false;
		}
		const int64 Number = FCString::Atoi64(*Token);
		if (Number < Minimum || Number > Maximum || LexToString(Number) != Token)
		{
			return false;
		}
		Out = Number;
		return true;
	}

	bool Integer(const FJsonObject& Object, const TCHAR* Field, int64& Out)
	{
		// 旧清单的写入和 Runtime 解析都经过 double，不能接受超过安全整数范围的文件大小。
		return ReadInteger(Object, Field, Out, 0, 9007199254740991LL);
	}

	bool Integer(const FJsonObject& Object, const TCHAR* Field, int32& Out, int32 Minimum, int32 Maximum)
	{
		int64 Number;
		if (!ReadInteger(Object, Field, Number, Minimum, Maximum))
		{
			return false;
		}
		Out = static_cast<int32>(Number);
		return true;
	}
}
