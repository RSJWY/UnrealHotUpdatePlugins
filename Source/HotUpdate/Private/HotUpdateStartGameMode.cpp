// Copyright czm. All Rights Reserved.

#include "HotUpdateStartGameMode.h"
#include "HotUpdateStartWidget.h"
#include "HotUpdate.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/HUD.h"
#include "Kismet/GameplayStatics.h"

AHotUpdateStartGameMode::AHotUpdateStartGameMode()
{
	// 启动地图不生成任何 Pawn/默认角色，避免加载业务角色资源
	DefaultPawnClass = nullptr;
	PlayerControllerClass = APlayerController::StaticClass();
	HUDClass = AHUD::StaticClass();
	StartWidgetClass = UHotUpdateStartWidget::StaticClass();
}

void AHotUpdateStartGameMode::StartPlay()
{
	Super::StartPlay();

	if (GetNetMode() == NM_DedicatedServer || IsRunningDedicatedServer())
	{
		return;
	}

	if (APlayerController* PC = UGameplayStatics::GetPlayerController(this, 0))
	{
		PC->bShowMouseCursor = true;
		PC->SetInputMode(FInputModeUIOnly());

		if (!StartWidget && StartWidgetClass)
		{
			StartWidget = CreateWidget<UHotUpdateStartWidget>(PC, StartWidgetClass);
			if (StartWidget)
			{
				StartWidget->AddToViewport(0);
				UE_LOG(LogHotUpdate, Log, TEXT("HotUpdateStartGameMode: launcher UI created"));
			}
		}
	}
}

void AHotUpdateStartGameMode::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (StartWidget)
	{
		StartWidget->RemoveFromParent();
		StartWidget = nullptr;
	}

	Super::EndPlay(EndPlayReason);
}
