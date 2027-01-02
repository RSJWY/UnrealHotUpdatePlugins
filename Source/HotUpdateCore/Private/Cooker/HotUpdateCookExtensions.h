// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreTypes.h"

namespace HotUpdateCook
{
	// 规划时可声明为必需；未声明的后缀仅在实际产生时纳入 Cook 记录。
	inline constexpr const TCHAR* SidecarExtensions[] =
	{
		TEXT(".uexp"), TEXT(".ubulk"), TEXT(".m.ubulk"), TEXT(".ubulk2"), TEXT(".uptnl")
	};
}
