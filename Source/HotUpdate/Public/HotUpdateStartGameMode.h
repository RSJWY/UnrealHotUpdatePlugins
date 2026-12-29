// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "HotUpdateStartGameMode.generated.h"

class UHotUpdateStartWidget;

/**
 * 热更启动地图专用 GameMode
 *
 * 不生成默认 Pawn，不依赖任何项目蓝图或资源，只在本地客户端创建并显示热更启动界面。
 */
UCLASS()
class HOTUPDATE_API AHotUpdateStartGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	AHotUpdateStartGameMode();

	virtual void StartPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

protected:
	/// 创建的启动界面类（默认使用纯 C++ 的 UHotUpdateStartWidget，子类蓝图可替换）
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "HotUpdate")
	TSubclassOf<UHotUpdateStartWidget> StartWidgetClass;

private:
	UPROPERTY(Transient)
	TObjectPtr<UHotUpdateStartWidget> StartWidget;
};
