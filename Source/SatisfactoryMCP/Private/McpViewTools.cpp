// Seeing the game: a picture of the player's screen, or of the world from any camera placed by
// the caller. Each picture is returned to the agent as an image and kept as a PNG under
// Saved/Screenshots/MCP, with a line in index.jsonl describing how it was taken.

#include "McpGame.h"
#include "McpToolRegistry.h"

#include "Camera/PlayerCameraManager.h"
#include "CollisionQueryParams.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/GameViewportClient.h"
#include "Engine/SceneCapture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "ImageUtils.h"
#include "Misc/Base64.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "TextureResource.h"
#include "UnrealClient.h"

#include <atomic>

namespace
{
	FString PictureDirectory()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Screenshots"), TEXT("MCP")));
	}

	/** Encodes the pixels, keeps them as a PNG with an index line, and returns the tool result carrying the image. */
	FMcpToolResult Deliver(const FString& Kind, int32 Width, int32 Height, TArray<FColor>& Pixels, const TSharedRef<FJsonObject>& Info)
	{
		for (FColor& Pixel : Pixels)
		{
			Pixel.A = 255;
		}
		TArray64<uint8> Png;
		FImageUtils::PNGCompressImageArray(Width, Height, TArrayView64<const FColor>(Pixels.GetData(), Pixels.Num()), Png);
		if (Png.Num() == 0)
		{
			return McpGame::Error(TEXT("the picture could not be encoded"));
		}

		const FString Stamp = FDateTime::Now().ToString(TEXT("%Y%m%d-%H%M%S-%s"));
		const FString Directory = PictureDirectory();
		const FString Path = FPaths::Combine(Directory, FString::Printf(TEXT("%s-%s.png"), *Stamp, *Kind));
		IFileManager::Get().MakeDirectory(*Directory, true);
		const bool bSaved = FFileHelper::SaveArrayToFile(TArrayView<const uint8>(Png.GetData(), static_cast<int32>(Png.Num())), *Path);

		Info->SetStringField(TEXT("kind"), Kind);
		Info->SetNumberField(TEXT("width"), Width);
		Info->SetNumberField(TEXT("height"), Height);
		Info->SetStringField(TEXT("taken"), FDateTime::Now().ToIso8601());
		Info->SetStringField(TEXT("path"), bSaved ? Path : FString());
		if (bSaved)
		{
			FString Line;
			const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Line);
			FJsonSerializer::Serialize(Info, Writer);
			FFileHelper::SaveStringToFile(Line + TEXT("\n"), *FPaths::Combine(Directory, TEXT("index.jsonl")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_Append);
		}

		FMcpToolResult Result = McpGame::Ok(Info);
		Result.ImageBase64 = FBase64::Encode(Png.GetData(), static_cast<uint32>(Png.Num()));
		Result.ImageMimeType = TEXT("image/png");
		return Result;
	}

	TSharedRef<FJsonObject> CameraToJson(const FVector& Location, const FRotator& Rotation, double Fov)
	{
		const TSharedRef<FJsonObject> Camera = MakeShared<FJsonObject>();
		Camera->SetObjectField(TEXT("at"), McpGame::PointToJson(Location));
		Camera->SetNumberField(TEXT("yaw"), Rotation.Yaw);
		Camera->SetNumberField(TEXT("pitch"), Rotation.Pitch);
		Camera->SetNumberField(TEXT("fov"), Fov);
		return Camera;
	}

	// The player's own screen, as the game renders it this frame.
	FMcpToolResult ToolScreenshot(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		bool bShowUi = false;
		Args->TryGetBoolField(TEXT("ui"), bShowUi);
		double MaxWidth = 1280;
		McpGame::ReadNumber(Args, TEXT("max_width"), MaxWidth);

		struct FCapture
		{
			std::atomic<bool> bDone{false};
			int32 Width = 0;
			int32 Height = 0;
			TArray<FColor> Pixels;
		};
		static std::atomic<bool> bBusy{false};
		if (bBusy.exchange(true))
		{
			return McpGame::Error(TEXT("another screenshot is being taken"));
		}
		const TSharedRef<FCapture, ESPMode::ThreadSafe> Capture = MakeShared<FCapture, ESPMode::ThreadSafe>();
		FDelegateHandle Handle;
		TSharedRef<FJsonObject> Info = MakeShared<FJsonObject>();
		const bool bRequested = McpGame::RunOnGameThread([World, bShowUi, Capture, &Handle, &Info]()
		{
			// While a listener is bound, the engine hands the pixels to it instead of writing a file.
			Handle = UGameViewportClient::OnScreenshotCaptured().AddLambda([Capture](int32 Width, int32 Height, const TArray<FColor>& Colors)
			{
				if (Capture->bDone.load())
				{
					return;
				}
				Capture->Width = Width;
				Capture->Height = Height;
				Capture->Pixels = Colors;
				Capture->bDone.store(true);
			});
			FScreenshotRequest::RequestScreenshot(bShowUi);
			if (const APlayerController* Pc = World->GetFirstPlayerController())
			{
				if (const APlayerCameraManager* Cam = Pc->PlayerCameraManager)
				{
					Info->SetObjectField(TEXT("camera"), CameraToJson(Cam->GetCameraLocation(), Cam->GetCameraRotation(), Cam->GetFOVAngle()));
				}
			}
		});
		const double Start = FPlatformTime::Seconds();
		while (bRequested && !Capture->bDone.load() && FPlatformTime::Seconds() - Start < 10.0)
		{
			FPlatformProcess::Sleep(0.01f);
		}
		McpGame::RunOnGameThread([Handle]()
		{
			UGameViewportClient::OnScreenshotCaptured().Remove(Handle);
		});
		bBusy.store(false);
		if (!Capture->bDone.load())
		{
			return McpGame::Error(TEXT("the game did not deliver a screenshot within 10 s"));
		}
		Info->SetBoolField(TEXT("ui"), bShowUi);
		Info->SetNumberField(TEXT("screenWidth"), Capture->Width);
		Info->SetNumberField(TEXT("screenHeight"), Capture->Height);
		const int32 Limit = static_cast<int32>(MaxWidth);
		if (Limit > 0 && Capture->Width > Limit)
		{
			const int32 SmallHeight = FMath::Max(1, FMath::RoundToInt(static_cast<double>(Capture->Height) * Limit / Capture->Width));
			TArray<FColor> Small;
			FImageUtils::ImageResize(Capture->Width, Capture->Height, Capture->Pixels, Limit, SmallHeight, Small, false);
			return Deliver(TEXT("screen"), Limit, SmallHeight, Small, Info);
		}
		return Deliver(TEXT("screen"), Capture->Width, Capture->Height, Capture->Pixels, Info);
	}

	// The world from any camera: placed at x,y,z, turned by yaw/pitch or aimed at look_x/y/z.
	// Without a position it looks from the player's camera.
	FMcpToolResult ToolView(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = McpGame::GetGameWorld();
		if (!World)
		{
			return McpGame::Error(TEXT("no active game world"));
		}
		FVector Location = FVector::ZeroVector;
		bool bPlaced = McpGame::ReadPoint(Args, TEXT(""), Location);
		FVector LookAt = FVector::ZeroVector;
		bool bLookAt = McpGame::ReadPoint(Args, TEXT("look_"), LookAt);
		// With distance, x,y,z name the target when look_x/y/z are not given.
		if (Args->HasField(TEXT("distance")) && bPlaced && !bLookAt)
		{
			LookAt = Location;
			bLookAt = true;
			bPlaced = false;
		}
		double Yaw = 0, Pitch = 0, Fov = 90, Width = 1280, Height = 720, Frames = 8;
		const bool bYaw = McpGame::ReadNumber(Args, TEXT("yaw"), Yaw);
		const bool bPitch = McpGame::ReadNumber(Args, TEXT("pitch"), Pitch);
		const bool bFov = McpGame::ReadNumber(Args, TEXT("fov"), Fov);
		McpGame::ReadNumber(Args, TEXT("width"), Width);
		McpGame::ReadNumber(Args, TEXT("height"), Height);
		McpGame::ReadNumber(Args, TEXT("frames"), Frames);
		double Exposure = 0;
		const bool bExposure = McpGame::ReadNumber(Args, TEXT("exposure_bias"), Exposure);
		double Distance = 0;
		const bool bDistance = McpGame::ReadNumber(Args, TEXT("distance"), Distance);
		bool bClearLine = true;
		Args->TryGetBoolField(TEXT("clear_line"), bClearLine);
		if (bDistance && !bLookAt)
		{
			return McpGame::Error(TEXT("distance places the camera around a target: give look_x,look_y,look_z (or x,y,z)"));
		}
		if (Width < 16 || Height < 16 || Width > 7680 || Height > 4320)
		{
			return McpGame::Error(TEXT("width and height must be between 16x16 and 7680x4320"));
		}
		const int32 W = static_cast<int32>(Width);
		const int32 H = static_cast<int32>(Height);
		const int32 FrameCount = FMath::Clamp(static_cast<int32>(Frames), 1, 120);

		// Rooted while in use, so garbage collection between frames cannot take it.
		UTextureRenderTarget2D* Target = nullptr;
		TWeakObjectPtr<ASceneCapture2D> Camera;
		FVector CamLocation;
		FRotator CamRotation;
		double CamFov = Fov;
		FVector MovedFrom = FVector::ZeroVector;
		bool bMoved = false;
		int32 PassedNearTarget = 0;
		FString SetupError;
		const bool bSetUp = McpGame::RunOnGameThread([&]()
		{
			const APlayerController* Pc = World->GetFirstPlayerController();
			const APlayerCameraManager* PlayerCam = Pc ? Pc->PlayerCameraManager.Get() : nullptr;
			if (!bPlaced && !bDistance && !PlayerCam)
			{
				SetupError = TEXT("no position given and no player camera to look from");
				return;
			}
			CamLocation = bPlaced ? Location : (PlayerCam ? PlayerCam->GetCameraLocation() : FVector::ZeroVector);
			if (bDistance && !bPlaced)
			{
				// Around the target: from the direction yaw/pitch point to (default: from the south, 20 degrees up).
				const FRotator Toward(bPitch ? Pitch : -20.0, bYaw ? Yaw : -90.0, 0.0);
				CamLocation = LookAt - Toward.Vector() * McpGame::ToCm(Distance);
			}
			CamRotation = PlayerCam ? PlayerCam->GetCameraRotation() : FRotator::ZeroRotator;
			if (bPlaced)
			{
				CamRotation = FRotator::ZeroRotator;
			}
			if (bLookAt)
			{
				CamRotation = (LookAt - CamLocation).Rotation();
			}
			if (!(bDistance && !bPlaced))
			{
				if (bYaw) CamRotation.Yaw = Yaw;
				if (bPitch) CamRotation.Pitch = Pitch;
			}
			CamRotation.Roll = 0;
			if (bLookAt && bClearLine)
			{
				// Anything between the target and the camera would fill the picture: the camera moves
				// in front of it, half a metre toward the target.
				FCollisionQueryParams Query(SCENE_QUERY_STAT(McpViewLine), true);
				if (Pc && Pc->GetPawn())
				{
					Query.AddIgnoredActor(Pc->GetPawn());
				}
				// The target itself and whatever it stands in (a sign on a wall, a machine's own
				// mesh) are not in the way: hits starting inside something or within 2 m of the
				// target are passed through.
				FHitResult Hit;
				const FVector Away = (CamLocation - LookAt).GetSafeNormal();
				const FVector From = LookAt + Away * 50.0;
				for (int32 Try = 0; Try < 8; ++Try)
				{
					if (!World->LineTraceSingleByChannel(Hit, From, CamLocation, ECC_Visibility, Query))
					{
						break;
					}
					if (Hit.bStartPenetrating || FVector::Dist(Hit.Location, LookAt) < 200.0)
					{
						if (Hit.GetComponent())
						{
							Query.AddIgnoredComponent(Hit.GetComponent());
							++PassedNearTarget;
							continue;
						}
						break;
					}
					MovedFrom = CamLocation;
					bMoved = true;
					CamLocation = Hit.Location - Away * 50.0;
					break;
				}
			}
			if (!bFov && !bPlaced && PlayerCam)
			{
				CamFov = PlayerCam->GetFOVAngle();
			}

			Target = NewObject<UTextureRenderTarget2D>();
			Target->AddToRoot();
			Target->RenderTargetFormat = RTF_RGBA8;
			Target->ClearColor = FLinearColor::Black;
			Target->InitAutoFormat(W, H);
			Target->UpdateResourceImmediate(true);

			FActorSpawnParameters Params;
			Params.ObjectFlags |= RF_Transient;
			Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			ASceneCapture2D* Spawned = World->SpawnActor<ASceneCapture2D>(CamLocation, CamRotation, Params);
			if (!Spawned)
			{
				SetupError = TEXT("the camera could not be placed");
				return;
			}
			USceneCaptureComponent2D* Capture = Spawned->GetCaptureComponent2D();
			Capture->FOVAngle = static_cast<float>(CamFov);
			Capture->TextureTarget = Target;
			Capture->CaptureSource = ESceneCaptureSource::SCS_FinalColorLDR;
			Capture->bCaptureEveryFrame = false;
			Capture->bCaptureOnMovement = false;
			Capture->bAlwaysPersistRenderingState = true;
			// The camera's eye adapts within the few frames it captures, as the player's eye has
			// already adapted to the scene: without this a night scene stays at its first, dark exposure.
			Capture->PostProcessSettings.bOverride_AutoExposureSpeedUp = true;
			Capture->PostProcessSettings.AutoExposureSpeedUp = 200.f;
			Capture->PostProcessSettings.bOverride_AutoExposureSpeedDown = true;
			Capture->PostProcessSettings.AutoExposureSpeedDown = 200.f;
			if (bExposure)
			{
				Capture->PostProcessSettings.bOverride_AutoExposureBias = true;
				Capture->PostProcessSettings.AutoExposureBias = static_cast<float>(Exposure);
			}
			Camera = Spawned;
		});
		if (!bSetUp)
		{
			return McpGame::Error(TEXT("game thread timeout"));
		}
		if (!SetupError.IsEmpty())
		{
			return McpGame::Error(SetupError);
		}

		// One capture per game frame, so exposure and temporal effects settle before the last one.
		for (int32 I = 0; I < FrameCount; ++I)
		{
			McpGame::RunOnGameThread([&Camera]()
			{
				if (ASceneCapture2D* Cam = Camera.Get())
				{
					Cam->GetCaptureComponent2D()->CaptureScene();
				}
			});
			FPlatformProcess::Sleep(0.02f);
		}

		TArray<FColor> Pixels;
		McpGame::RunOnGameThread([&Camera, &Target, &Pixels]()
		{
			if (FTextureRenderTargetResource* Resource = Target ? Target->GameThread_GetRenderTargetResource() : nullptr)
			{
				Resource->ReadPixels(Pixels);
			}
			if (ASceneCapture2D* Cam = Camera.Get())
			{
				Cam->Destroy();
			}
		}, 30.f);
		McpGame::RunOnGameThread([Target]()
		{
			if (Target)
			{
				Target->RemoveFromRoot();
			}
		});
		if (Pixels.Num() != W * H)
		{
			return McpGame::Error(TEXT("the camera produced no picture"));
		}
		const TSharedRef<FJsonObject> Info = MakeShared<FJsonObject>();
		Info->SetObjectField(TEXT("camera"), CameraToJson(CamLocation, CamRotation, CamFov));
		Info->SetNumberField(TEXT("frames"), FrameCount);
		if (bMoved)
		{
			Info->SetObjectField(TEXT("movedInFrontOfBlockFrom"), McpGame::PointToJson(MovedFrom));
		}
		if (PassedNearTarget > 0)
		{
			Info->SetNumberField(TEXT("passedThroughNearTarget"), PassedNearTarget);
		}
		if (bExposure)
		{
			Info->SetNumberField(TEXT("exposure_bias"), Exposure);
		}
		return Deliver(TEXT("view"), W, H, Pixels, Info);
	}

	FMcpToolRegistrar RegisterScreenshot({
		TEXT("screenshot"),
		LR"json({"name":"screenshot","description":"Picture of the player's screen as the game renders it now, returned as an image. Args: ui (bool, default false: include the HUD and menus), max_width (default 1280, shrinks larger screens keeping the shape; 0 = full size). Also kept as a PNG under Saved/Screenshots/MCP (path returned) with a line in index.jsonl there.","inputSchema":{"type":"object","properties":{"ui":{"type":"boolean"},"max_width":{"type":"integer"}}}})json",
		&ToolScreenshot});

	FMcpToolRegistrar RegisterView({
		TEXT("view"),
		LR"json({"name":"view","description":"Picture of the world from any camera, returned as an image, without moving the player. Camera at x,y,z (meters); aim with look_x,look_y,look_z or yaw/pitch (degrees; yaw 0 = +X east, 90 = +Y south; pitch negative looks down). Without x,y,z it looks from the player's camera. Or give look_x/y/z (or x,y,z) with distance (meters) to place the camera around the target: yaw/pitch then say where it looks from (default yaw -90 = from the south, pitch -20 = from above). clear_line (default true): if something stands between the target and the camera, the camera moves in front of it; whatever the target sits in or touches (within 2 m) is not counted as in the way. fov (default 90), width/height (default 1280x720), frames (captures before the kept one, default 8, so lighting settles), exposure_bias (if the picture is too dark or bright). Areas far from the player may be unloaded or low detail. Kept as a PNG under Saved/Screenshots/MCP with a line in index.jsonl.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"look_x":{"type":"number"},"look_y":{"type":"number"},"look_z":{"type":"number"},"yaw":{"type":"number"},"pitch":{"type":"number"},"fov":{"type":"number"},"width":{"type":"integer"},"height":{"type":"integer"},"frames":{"type":"integer"},"exposure_bias":{"type":"number"},"distance":{"type":"number"},"clear_line":{"type":"boolean"}}}})json",
		&ToolView});
}
