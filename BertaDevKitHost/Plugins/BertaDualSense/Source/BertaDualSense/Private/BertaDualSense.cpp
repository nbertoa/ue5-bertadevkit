#include "BertaDualSense.h"

#include "Features/IModularFeatures.h"
#include "GenericPlatform/GenericInputDeviceMap.h"
#include "GenericPlatform/IInputInterface.h"
#include "GenericPlatform/GenericPlatformInputDeviceMapper.h"
#include "GenericPlatform/InputDeviceRegistry.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/IPluginManager.h"
#include "InputCoreTypes.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Paths.h"
#include "SDL3/SDL.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogBertaDualSense, Log, All);

namespace
{
	constexpr Uint16 SonyVendorId = 0x054C;
	constexpr Uint16 DualSenseProductId = 0x0CE6;
	constexpr Uint16 DualSenseEdgeProductId = 0x0DF2;
	constexpr int32 NumGamepadButtons = 27;
	constexpr int32 TouchpadClickButtonIndex = 24;
	constexpr int32 PsButtonIndex = 25;
	constexpr int32 MicrophoneButtonIndex = 26;
	constexpr int32 LeftStickDeadZone = 7849;
	constexpr int32 RightStickDeadZone = 8689;
	constexpr float TriggerThreshold = 30.0f / 255.0f;
	constexpr Uint32 RumbleDurationMilliseconds = 1000;
	constexpr double OpenRetryCooldownSeconds = 1.5;
	constexpr int32 NumEdgeButtons = 4;
	constexpr int32 TriggerEffectSize = 11;
	constexpr Uint8 EnableRightTrigger = 0x04;
	constexpr Uint8 EnableLeftTrigger = 0x08;
	constexpr Uint8 EnableMicLight = 0x01;
	const FName EdgeButtonKeys[NumEdgeButtons] = {
		FName(TEXT("BertaDualSense_Edge_RightPaddle")),
		FName(TEXT("BertaDualSense_Edge_LeftPaddle")),
		FName(TEXT("BertaDualSense_Edge_RightFn")),
		FName(TEXT("BertaDualSense_Edge_LeftFn"))
	};
	const FName Touchpad2XKey(TEXT("BertaDualSense_Touchpad2_X"));
	const FName Touchpad2YKey(TEXT("BertaDualSense_Touchpad2_Y"));
	const FName Touchpad2TouchedKey(TEXT("BertaDualSense_Touchpad2_Touched"));
	struct FPS5EffectsState
	{
		Uint8 EnableBits1 = 0, EnableBits2 = 0, RumbleRight = 0, RumbleLeft = 0, HeadphoneVolume = 0, SpeakerVolume = 0,
			MicrophoneVolume = 0, AudioEnableBits = 0, MicLightMode = 0, AudioMuteBits = 0;
		Uint8 RightTrigger[TriggerEffectSize] = {};
		Uint8 LeftTrigger[TriggerEffectSize] = {};
		Uint8 Reserved1[6] = {};
		Uint8 EnableBits3 = 0;
		Uint8 Reserved2[2] = {};
		Uint8 LedAnimation = 0, LedBrightness = 0, PadLights = 0, LedRed = 0, LedGreen = 0, LedBlue = 0;
	};
	static_assert(sizeof(FPS5EffectsState) == 47);

	const FGamepadKeyNames::Type GamepadButtonKeys[NumGamepadButtons] =
	{
		FGamepadKeyNames::FaceButtonBottom,
		FGamepadKeyNames::FaceButtonRight,
		FGamepadKeyNames::FaceButtonLeft,
		FGamepadKeyNames::FaceButtonTop,
		FGamepadKeyNames::LeftShoulder,
		FGamepadKeyNames::RightShoulder,
		FGamepadKeyNames::SpecialRight,
		FGamepadKeyNames::SpecialLeft,
		FGamepadKeyNames::LeftThumb,
		FGamepadKeyNames::RightThumb,
		FGamepadKeyNames::LeftTriggerThreshold,
		FGamepadKeyNames::RightTriggerThreshold,
		FGamepadKeyNames::DPadUp,
		FGamepadKeyNames::DPadDown,
		FGamepadKeyNames::DPadLeft,
		FGamepadKeyNames::DPadRight,
		FGamepadKeyNames::LeftStickUp,
		FGamepadKeyNames::LeftStickDown,
		FGamepadKeyNames::LeftStickLeft,
		FGamepadKeyNames::LeftStickRight,
		FGamepadKeyNames::RightStickUp,
		FGamepadKeyNames::RightStickDown,
		FGamepadKeyNames::RightStickLeft,
		FGamepadKeyNames::RightStickRight,
		FName(TEXT("BertaDualSense_TouchpadClick")),
		FName(TEXT("BertaDualSense_PSButton")),
		FName(TEXT("BertaDualSense_MicrophoneButton")),
	};

	float NormalizeSignedAxis(const Sint16 AxisValue)
	{
		return static_cast<float>(AxisValue) / (AxisValue <= 0 ? 32768.0f : 32767.0f);
	}

	float NormalizeTriggerAxis(const Sint16 AxisValue)
	{
		return static_cast<float>(AxisValue) / 32767.0f;
	}

	Uint16 ToRumbleMagnitude(const float Value)
	{
		return static_cast<Uint16>(FMath::RoundToInt(FMath::Clamp(Value, 0.0f, 1.0f) * 65535.0f));
	}

	FString ToUnrealString(const char* String)
	{
		return String ? UTF8_TO_TCHAR(String) : FString();
	}

	bool IsSupportedDualSense(const Uint16 VendorId, const Uint16 ProductId)
	{
		return VendorId == SonyVendorId && (ProductId == DualSenseProductId || ProductId == DualSenseEdgeProductId);
	}

	struct FOpenRetryState
	{
		double NextAttemptSeconds = 0.0;
		bool bInitialFailureLogged = false;
	};

	struct FOpenRetryPolicy
	{
		bool CanAttempt(const SDL_JoystickID InstanceId, const double NowSeconds) const
		{
			const FOpenRetryState* State = Retries.Find(InstanceId);
			return State == nullptr || NowSeconds >= State->NextAttemptSeconds;
		}

		bool RecordFailure(const SDL_JoystickID InstanceId, const double NowSeconds)
		{
			FOpenRetryState& State = Retries.FindOrAdd(InstanceId);
			const bool bLogInitialFailure = !State.bInitialFailureLogged;
			State.bInitialFailureLogged = true;
			State.NextAttemptSeconds = NowSeconds + OpenRetryCooldownSeconds;
			return bLogInitialFailure;
		}

		void Forget(const SDL_JoystickID InstanceId) { Retries.Remove(InstanceId); }
		void Reset() { Retries.Reset(); }

		void RemoveNoLongerPresent(const TSet<SDL_JoystickID>& PresentGamepads)
		{
			for (auto It = Retries.CreateIterator(); It; ++It)
			{
				if (!PresentGamepads.Contains(It.Key()))
				{
					It.RemoveCurrent();
				}
			}
		}

	private:
		TMap<SDL_JoystickID, FOpenRetryState> Retries;
	};

	FName GetHardwareDeviceIdentifier(const Uint16 ProductId)
	{
		return ProductId == DualSenseEdgeProductId ? FName(TEXT("DualSenseEdge")) : FName(TEXT("DualSense"));
	}

	struct FConnectedDualSense
	{
		SDL_Gamepad* Gamepad = nullptr;
		FInputDeviceId InputDeviceId = INPUTDEVICEID_NONE;
		FPlatformUserId PlatformUserId = PLATFORMUSERID_NONE;
		bool ButtonStates[NumGamepadButtons] = { false };
		double NextRepeatTime[NumGamepadButtons] = { 0.0 };
		Sint16 LeftXAnalog = 0;
		Sint16 LeftYAnalog = 0;
		Sint16 RightXAnalog = 0;
		Sint16 RightYAnalog = 0;
		Sint16 LeftTriggerAnalog = 0;
		Sint16 RightTriggerAnalog = 0;
		FForceFeedbackValues ForceFeedback;
		bool bSupportsRumble = false;
		bool bRumbleFailureLogged = false;
		bool bHasTouchpad = false;
		int32 TouchpadFingerCount = 0;
		int32 PrimaryTouchpadFinger = INDEX_NONE;
		bool bTouchpadTouched = false;
		float TouchpadX = 0.0f;
		float TouchpadY = 0.0f;
		int32 SecondaryTouchpadFinger = INDEX_NONE;
		bool bTouchpad2Touched = false;
		float Touchpad2X = 0.0f;
		float Touchpad2Y = 0.0f;
		bool bTouchpadQueryFailureLogged = false;
		Uint16 ProductId = 0;
		bool EdgeButtonStates[NumEdgeButtons] = {};
		double EdgeNextRepeatTime[NumEdgeButtons] = {};
		bool bSupportsRgbLed = false;
		bool bSupportsPlayerLed = false;
		bool bAccelerometerEnabled = false;
		bool bGyroscopeEnabled = false;
		bool bSupportsAccelerometer = false;
		bool bSupportsGyroscope = false;
		bool bSensorFailureLogged = false;
		bool bAdvancedOutputFailureLogged = false;
		bool bMicrophoneLedOn = false;
		Uint8 LeftTriggerEffect[TriggerEffectSize] = {};
		Uint8 RightTriggerEffect[TriggerEffectSize] = {};
		bool bLeftTriggerEffectActive = false;
		bool bRightTriggerEffectActive = false;
	};
}

class FBertaDualSenseInputDevice final : public IInputDevice
{
	public:
		explicit FBertaDualSenseInputDevice(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
			: MessageHandler(InMessageHandler)
		{
			GConfig->GetFloat(TEXT("/Script/Engine.InputSettings"), TEXT("InitialButtonRepeatDelay"), InitialButtonRepeatDelay, GInputIni);
			GConfig->GetFloat(TEXT("/Script/Engine.InputSettings"), TEXT("ButtonRepeatDelay"), ButtonRepeatDelay, GInputIni);
		}

		virtual ~FBertaDualSenseInputDevice() override
		{
			Shutdown();
		}

		void Shutdown()
		{
			if (bShutdown)
			{
				return;
			}

			bShutdown = true;
			DisconnectAllDevices();
			OpenRetries.Reset();
			UnavailableIdentityLogged.Empty();
			bGamepadEnumerationFailureLogged = false;
		}

		virtual void Tick(float DeltaTime) override
		{
			if (bShutdown)
			{
				return;
			}

			SDL_UpdateGamepads();

			int GamepadCount = 0;
			SDL_JoystickID* GamepadIds = SDL_GetGamepads(&GamepadCount);
			if (!GamepadIds)
			{
				if (!bGamepadEnumerationFailureLogged)
				{
					bGamepadEnumerationFailureLogged = true;
					UE_LOG(LogBertaDualSense, Error, TEXT("SDL_GetGamepads failed; preserving current DualSense connections: %s"), UTF8_TO_TCHAR(SDL_GetError()));
				}
				return;
			}

			bGamepadEnumerationFailureLogged = false;
			TSet<SDL_JoystickID> PresentGamepads;

			for (int Index = 0; Index < GamepadCount; ++Index)
			{
				PresentGamepads.Add(GamepadIds[Index]);
			}

			for (auto It = ConnectedDevices.CreateIterator(); It; ++It)
			{
				if (!PresentGamepads.Contains(It.Key()))
				{
					DisconnectDevice(It.Key(), It.Value());
					It.RemoveCurrent();
				}
			}

			for (const SDL_JoystickID InstanceId : PresentGamepads)
			{
				if (ConnectedDevices.Contains(InstanceId))
				{
					continue;
				}

				const Uint16 VendorId = SDL_GetGamepadVendorForID(InstanceId);
				const Uint16 ProductId = SDL_GetGamepadProductForID(InstanceId);
				if (VendorId == 0 || ProductId == 0)
				{
					if (!UnavailableIdentityLogged.Contains(InstanceId))
					{
						UnavailableIdentityLogged.Add(InstanceId);
						UE_LOG(
							LogBertaDualSense,
							Warning,
							TEXT("Ignoring SDL gamepad %u because VID/PID is unavailable (VID=%04X PID=%04X, Name='%s')."),
							InstanceId,
							VendorId,
							ProductId,
							*ToUnrealString(SDL_GetGamepadNameForID(InstanceId)));
					}
					continue;
				}

			if (IsSupportedDualSense(VendorId, ProductId)
				&& OpenRetries.CanAttempt(InstanceId, FPlatformTime::Seconds()))
				{
					ConnectDevice(InstanceId, VendorId, ProductId);
				}
			}

			SDL_free(GamepadIds);

			OpenRetries.RemoveNoLongerPresent(PresentGamepads);
			RemoveNoLongerPresent(UnavailableIdentityLogged, PresentGamepads);
		}

		virtual void SendControllerEvents() override
		{
			if (bShutdown)
			{
				return;
			}

			for (TPair<SDL_JoystickID, FConnectedDualSense>& Pair : ConnectedDevices)
			{
				SendControllerEvents(Pair.Value);
			}
		}

		virtual void SetMessageHandler(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler) override
		{
			MessageHandler = InMessageHandler;
		}

		virtual bool Exec(UWorld* InWorld, const TCHAR* Cmd, FOutputDevice& Ar) override { return false; }
		virtual bool IsGamepadAttached() const override { return !ConnectedDevices.IsEmpty(); }
		virtual void SetChannelValue(int32 ControllerId, FForceFeedbackChannelType ChannelType, float Value) override
		{
			const FPlatformUserId PlatformUserId = GetPlatformUserForControllerId(ControllerId);
			if (!PlatformUserId.IsValid())
			{
				return;
			}

			for (TPair<SDL_JoystickID, FConnectedDualSense>& Pair : ConnectedDevices)
			{
				FConnectedDualSense& ConnectedDevice = Pair.Value;
				if (ConnectedDevice.PlatformUserId == PlatformUserId && ConnectedDevice.bSupportsRumble)
				{
					SetForceFeedbackChannel(ConnectedDevice.ForceFeedback, ChannelType, Value);
					ApplyRumble(ConnectedDevice);
				}
			}
		}

		virtual void SetChannelValues(int32 ControllerId, const FForceFeedbackValues& Values) override
		{
			const FPlatformUserId PlatformUserId = GetPlatformUserForControllerId(ControllerId);
			if (!PlatformUserId.IsValid())
			{
				return;
			}

			for (TPair<SDL_JoystickID, FConnectedDualSense>& Pair : ConnectedDevices)
			{
				FConnectedDualSense& ConnectedDevice = Pair.Value;
				if (ConnectedDevice.PlatformUserId == PlatformUserId && ConnectedDevice.bSupportsRumble)
				{
					ConnectedDevice.ForceFeedback.LeftLarge = FMath::Clamp(Values.LeftLarge, 0.0f, 1.0f);
					ConnectedDevice.ForceFeedback.LeftSmall = FMath::Clamp(Values.LeftSmall, 0.0f, 1.0f);
					ConnectedDevice.ForceFeedback.RightLarge = FMath::Clamp(Values.RightLarge, 0.0f, 1.0f);
					ConnectedDevice.ForceFeedback.RightSmall = FMath::Clamp(Values.RightSmall, 0.0f, 1.0f);
					ApplyRumble(ConnectedDevice);
				}
			}
		}

		virtual void SetLightColor(int32 ControllerId, FColor Color) override
		{
			ForEachControllerDevice(
				ControllerId,
				[&Color](FConnectedDualSense& Device)
				{
					SetLight(Device, Color);
				});
		}

		virtual void ResetLightColor(int32 ControllerId) override
		{
			ForEachControllerDevice(
				ControllerId,
				[](FConnectedDualSense& Device)
				{
					SetLight(Device, FColor::Black);
				});
		}

		virtual void SetDeviceProperty(int32 ControllerId, const FInputDeviceProperty* Property) override
		{
			if (!Property)
			{
				return;
			}

			if (Property->Name == FInputDeviceLightColorProperty::PropertyName())
			{
				const FInputDeviceLightColorProperty& LightProperty = static_cast<const FInputDeviceLightColorProperty&>(*Property);
				ForEachControllerDevice(ControllerId, [&LightProperty](FConnectedDualSense& Device)
				{
					SetLight(Device, LightProperty.bEnable ? LightProperty.Color : FColor::Black);
				});
				return;
			}

			ForEachControllerDevice(ControllerId, [Property](FConnectedDualSense& Device)
			{
				SetTriggerProperty(Device, *Property);
			});
		}

		void SetMicrophoneLed(int32 ControllerId, bool bOn)
		{
			ForEachControllerDevice(
				ControllerId,
				[bOn](FConnectedDualSense& Device)
				{
					Device.bMicrophoneLedOn = bOn;
					SendPs5Effects(Device, false, false, true);
				});
		}

		void AppendConnectedDevices(TArray<FBertaDualSenseDeviceInfo>& Out, const FPlatformUserId User = PLATFORMUSERID_NONE) const
		{
			for (const TPair<SDL_JoystickID, FConnectedDualSense>& Pair : ConnectedDevices)
			{
				if (!User.IsValid() || Pair.Value.PlatformUserId == User)
				{
					FBertaDualSenseDeviceInfo Info;
					BuildDeviceInfo(Pair.Value, Info);
					Out.Add(MoveTemp(Info));
				}
			}
		}

		TArray<FBertaDualSenseDeviceInfo> GetConnectedDevicesForControllerId(int32 ControllerId) const
		{
			TArray<FBertaDualSenseDeviceInfo> Out;
			const FPlatformUserId User = GetPlatformUserForControllerId(ControllerId);
			if (User.IsValid())
			{
				AppendConnectedDevices(Out, User);
			}
			return Out;
		}

		bool GetDeviceInfo(const FBertaDualSenseDeviceHandle& Handle, FBertaDualSenseDeviceInfo& Out) const
		{
			if (const FConnectedDualSense* D = FindDevice(Handle))
			{
				BuildDeviceInfo(*D, Out);
				return true;
			}
			Out = {};
			return false;
		}

		bool IsDeviceConnected(const FBertaDualSenseDeviceHandle& Handle) const { return FindDevice(Handle) != nullptr; }
		bool SetLightColorForDevice(const FBertaDualSenseDeviceHandle& Handle, FColor Color)
		{
			if (FConnectedDualSense* D = FindDevice(Handle))
			{
				return SetLight(*D, Color);
			}
			return false;
		}

		bool ResetLightColorForDevice(const FBertaDualSenseDeviceHandle& Handle) { return SetLightColorForDevice(Handle, FColor::Black); }
		bool SetMicrophoneLedForDevice(const FBertaDualSenseDeviceHandle& Handle, bool bOn)
		{
			if (FConnectedDualSense* D = FindDevice(Handle))
			{
				D->bMicrophoneLedOn = bOn;
				return SendPs5Effects(*D, false, false, true);
			}
			return false;
		}

		virtual bool SupportsForceFeedback(int32 ControllerId) override
		{
			const FPlatformUserId PlatformUserId = GetPlatformUserForControllerId(ControllerId);
			if (!PlatformUserId.IsValid())
			{
				return false;
			}

			for (const TPair<SDL_JoystickID, FConnectedDualSense>& Pair : ConnectedDevices)
			{
				if (Pair.Value.PlatformUserId == PlatformUserId && Pair.Value.bSupportsRumble)
				{
					return true;
				}
			}

			return false;
		}

	private:
		FPlatformUserId GetPlatformUserForControllerId(const int32 ControllerId) const
		{
			IPlatformInputDeviceMapper& DeviceMapper = IPlatformInputDeviceMapper::Get();
			FPlatformUserId PlatformUserId = PLATFORMUSERID_NONE;
			FInputDeviceId InputDeviceId = INPUTDEVICEID_NONE;
			return DeviceMapper.RemapControllerIdToPlatformUserAndDevice(ControllerId, PlatformUserId, InputDeviceId) ? PlatformUserId : PLATFORMUSERID_NONE;
		}

		static void SetForceFeedbackChannel(FForceFeedbackValues& ForceFeedback, const FForceFeedbackChannelType ChannelType, const float Value)
		{
			const float ClampedValue = FMath::Clamp(Value, 0.0f, 1.0f);
			switch (ChannelType)
			{
			case FForceFeedbackChannelType::LEFT_LARGE:
				ForceFeedback.LeftLarge = ClampedValue;
				break;
			case FForceFeedbackChannelType::LEFT_SMALL:
				ForceFeedback.LeftSmall = ClampedValue;
				break;
			case FForceFeedbackChannelType::RIGHT_LARGE:
				ForceFeedback.RightLarge = ClampedValue;
				break;
			case FForceFeedbackChannelType::RIGHT_SMALL:
				ForceFeedback.RightSmall = ClampedValue;
				break;
			}
		}

		void ApplyRumble(FConnectedDualSense& ConnectedDevice)
		{
			const Uint16 LowFrequencyMagnitude = ToRumbleMagnitude(FMath::Max(ConnectedDevice.ForceFeedback.LeftLarge, ConnectedDevice.ForceFeedback.RightLarge));
			const Uint16 HighFrequencyMagnitude = ToRumbleMagnitude(FMath::Max(ConnectedDevice.ForceFeedback.LeftSmall, ConnectedDevice.ForceFeedback.RightSmall));
			if (!SDL_RumbleGamepad(ConnectedDevice.Gamepad, LowFrequencyMagnitude, HighFrequencyMagnitude, RumbleDurationMilliseconds))
			{
				if (!ConnectedDevice.bRumbleFailureLogged)
				{
					ConnectedDevice.bRumbleFailureLogged = true;
					UE_LOG(
						LogBertaDualSense,
						Warning,
						TEXT("SDL_RumbleGamepad failed for InputDeviceId %d: %s"),
						ConnectedDevice.InputDeviceId.GetId(),
						UTF8_TO_TCHAR(SDL_GetError()));
				}
			}
			else
			{
				ConnectedDevice.bRumbleFailureLogged = false;
			}
		}

		template <typename TFunction> void ForEachControllerDevice(int32 ControllerId, TFunction&& Function)
		{
			const FPlatformUserId User = GetPlatformUserForControllerId(ControllerId);
			if (!User.IsValid())
			{
				return;
			}
			for (TPair<SDL_JoystickID, FConnectedDualSense>& Pair : ConnectedDevices)
			{
				if (Pair.Value.PlatformUserId == User)
				{
					Function(Pair.Value);
				}
			}
		}

		FConnectedDualSense* FindDevice(const FBertaDualSenseDeviceHandle& Handle)
		{
			for (TPair<SDL_JoystickID, FConnectedDualSense>& Pair : ConnectedDevices)
			{
				if (Pair.Value.InputDeviceId.GetId() == Handle.DeviceId)
				{
					return &Pair.Value;
				}
			}
			return nullptr;
		}

		const FConnectedDualSense* FindDevice(const FBertaDualSenseDeviceHandle& Handle) const
		{
			for (const TPair<SDL_JoystickID, FConnectedDualSense>& Pair : ConnectedDevices)
			{
				if (Pair.Value.InputDeviceId.GetId() == Handle.DeviceId)
				{
					return &Pair.Value;
				}
			}
			return nullptr;
		}

		static EBertaDualSenseConnectionType ToConnection(const SDL_JoystickConnectionState S)
		{
			return S == SDL_JOYSTICK_CONNECTION_WIRED
				? EBertaDualSenseConnectionType::Wired
				: S == SDL_JOYSTICK_CONNECTION_WIRELESS ? EBertaDualSenseConnectionType::Wireless : EBertaDualSenseConnectionType::Unknown;
		}

		static EBertaDualSensePowerState ToPower(const SDL_PowerState S)
		{
			switch (S)
			{
			case SDL_POWERSTATE_ON_BATTERY:
				return EBertaDualSensePowerState::OnBattery;
			case SDL_POWERSTATE_NO_BATTERY:
				return EBertaDualSensePowerState::NoBattery;
			case SDL_POWERSTATE_CHARGING:
				return EBertaDualSensePowerState::Charging;
			case SDL_POWERSTATE_CHARGED:
				return EBertaDualSensePowerState::Charged;
			default:
				return EBertaDualSensePowerState::Unknown;
			}
		}

		static void BuildDeviceInfo(const FConnectedDualSense& D, FBertaDualSenseDeviceInfo& O)
		{
			O = {};
			O.Device.DeviceId = D.InputDeviceId.GetId();
			O.Model = D.ProductId == DualSenseEdgeProductId ? EBertaDualSenseModel::DualSenseEdge : EBertaDualSenseModel::DualSense;
			O.ConnectionType = ToConnection(SDL_GetGamepadConnectionState(D.Gamepad));
			int Percent = -1;
			O.PowerState = ToPower(SDL_GetGamepadPowerInfo(D.Gamepad, &Percent));
			O.BatteryPercent = Percent >= 0 && Percent <= 100 ? Percent : -1;
			O.FirmwareVersion = SDL_GetGamepadFirmwareVersion(D.Gamepad);
			O.SerialNumber = ToUnrealString(SDL_GetGamepadSerial(D.Gamepad));
			O.Name = ToUnrealString(SDL_GetGamepadName(D.Gamepad));
			O.ProductId = D.ProductId;
			O.bSupportsRumble = D.bSupportsRumble;
			O.bSupportsRgbLed = D.bSupportsRgbLed;
			O.bSupportsPlayerLed = D.bSupportsPlayerLed;
			O.bHasTouchpad = D.bHasTouchpad;
			O.bSupportsAccelerometer = D.bSupportsAccelerometer;
			O.bSupportsGyroscope = D.bSupportsGyroscope;
		}

		static bool SetLight(FConnectedDualSense& Device, FColor Color)
		{
			if (!Device.bSupportsRgbLed)
			{
				return false;
			}
			if (SDL_SetGamepadLED(Device.Gamepad, Color.R, Color.G, Color.B))
			{
				return true;
			}
			UE_LOG(
				LogBertaDualSense,
				Warning,
				TEXT("SDL_SetGamepadLED failed for InputDeviceId %d: %s"),
				Device.InputDeviceId.GetId(),
				UTF8_TO_TCHAR(SDL_GetError()));
			return false;
		}

		static void ClearTrigger(Uint8 (&E)[TriggerEffectSize])
		{
			FMemory::Memzero(E);
			E[0] = 0x05;
		}

		static void FeedbackTrigger(Uint8 (&E)[TriggerEffectSize], int32 Position, int32 Strength)
		{
			FMemory::Memzero(E);
			E[0] = 0x01;
			E[1] = static_cast<Uint8>(FMath::Clamp(Position, 0, 255));
			E[2] = static_cast<Uint8>(FMath::Clamp(Strength, 0, 255));
		}

		static void VibrationTrigger(Uint8 (&E)[TriggerEffectSize], int32 Position, int32 Frequency, int32 Strength)
		{
			FMemory::Memzero(E);
			E[0] = 0x06;
			E[1] = static_cast<Uint8>(FMath::Clamp(Position, 0, 255));
			E[2] = static_cast<Uint8>(FMath::Clamp(Strength, 0, 255));
			E[3] = static_cast<Uint8>(FMath::Clamp(Frequency, 0, 255));
		}

		static void ResistanceTrigger(Uint8 (&E)[TriggerEffectSize], int32 StartPosition, int32 StartStrength, int32 EndStrength)
		{
			FeedbackTrigger(E, StartPosition, (FMath::Clamp(StartStrength, 0, 255) + FMath::Clamp(EndStrength, 0, 255)) / 2);
		}

		static bool SendPs5Effects(FConnectedDualSense& D, bool L, bool R, bool M)
		{
			FPS5EffectsState E;
			if (R)
			{
				E.EnableBits1 |= EnableRightTrigger;
				FMemory::Memcpy(E.RightTrigger, D.RightTriggerEffect, TriggerEffectSize);
			}
			if (L)
			{
				E.EnableBits1 |= EnableLeftTrigger;
				FMemory::Memcpy(E.LeftTrigger, D.LeftTriggerEffect, TriggerEffectSize);
			}
			if (M)
			{
				E.EnableBits2 |= EnableMicLight;
				E.MicLightMode = D.bMicrophoneLedOn ? 1 : 0;
			}
			if (SDL_SendGamepadEffect(D.Gamepad, &E, sizeof(E)))
			{
				D.bAdvancedOutputFailureLogged = false;
				return true;
			}
			if (!D.bAdvancedOutputFailureLogged)
			{
				D.bAdvancedOutputFailureLogged = true;
				UE_LOG(
					LogBertaDualSense,
					Warning,
					TEXT("SDL_SendGamepadEffect failed for InputDeviceId %d: %s"),
					D.InputDeviceId.GetId(),
					UTF8_TO_TCHAR(SDL_GetError()));
			}
			return false;
		}

		static void SetTriggerProperty(FConnectedDualSense& D, const FInputDeviceProperty& P)
		{
			bool L = false, R = false;
			if (P.Name == FInputDeviceTriggerResetProperty::PropertyName())
			{
				const auto& V = static_cast<const FInputDeviceTriggerResetProperty&>(P);
				L = EnumHasAnyFlags(V.AffectedTriggers, EInputDeviceTriggerMask::Left);
				R = EnumHasAnyFlags(V.AffectedTriggers, EInputDeviceTriggerMask::Right);
				if (L)
				{
					ClearTrigger(D.LeftTriggerEffect);
					D.bLeftTriggerEffectActive = false;
				}
				if (R)
				{
					ClearTrigger(D.RightTriggerEffect);
					D.bRightTriggerEffectActive = false;
				}
			}
			else if (P.Name == FInputDeviceTriggerFeedbackProperty::PropertyName())
			{
				const auto& V = static_cast<const FInputDeviceTriggerFeedbackProperty&>(P);
				L = EnumHasAnyFlags(V.AffectedTriggers, EInputDeviceTriggerMask::Left);
				R = EnumHasAnyFlags(V.AffectedTriggers, EInputDeviceTriggerMask::Right);
				if (L)
				{
					FeedbackTrigger(D.LeftTriggerEffect, V.Position, V.Strengh);
					D.bLeftTriggerEffectActive = true;
				}
				if (R)
				{
					FeedbackTrigger(D.RightTriggerEffect, V.Position, V.Strengh);
					D.bRightTriggerEffectActive = true;
				}
			}
			else if (P.Name == FInputDeviceTriggerResistanceProperty::PropertyName())
			{
				const auto& V = static_cast<const FInputDeviceTriggerResistanceProperty&>(P);
				L = EnumHasAnyFlags(V.AffectedTriggers, EInputDeviceTriggerMask::Left);
				R = EnumHasAnyFlags(V.AffectedTriggers, EInputDeviceTriggerMask::Right);
				if (L)
				{
					ResistanceTrigger(D.LeftTriggerEffect, V.StartPosition, V.StartStrengh, V.EndStrengh);
					D.bLeftTriggerEffectActive = true;
				}
				if (R)
				{
					ResistanceTrigger(D.RightTriggerEffect, V.StartPosition, V.StartStrengh, V.EndStrengh);
					D.bRightTriggerEffectActive = true;
				}
			}
			else if (P.Name == FInputDeviceTriggerVibrationProperty::PropertyName())
			{
				const auto& V = static_cast<const FInputDeviceTriggerVibrationProperty&>(P);
				L = EnumHasAnyFlags(V.AffectedTriggers, EInputDeviceTriggerMask::Left);
				R = EnumHasAnyFlags(V.AffectedTriggers, EInputDeviceTriggerMask::Right);
				if (L)
				{
					VibrationTrigger(D.LeftTriggerEffect, V.TriggerPosition, V.VibrationFrequency, V.VibrationAmplitude);
					D.bLeftTriggerEffectActive = true;
				}
				if (R)
				{
					VibrationTrigger(D.RightTriggerEffect, V.TriggerPosition, V.VibrationFrequency, V.VibrationAmplitude);
					D.bRightTriggerEffectActive = true;
				}
			}
			if (L || R)
			{
				SendPs5Effects(D, L, R, false);
			}
		}

		void SendControllerEvents(FConnectedDualSense& ConnectedDevice)
		{
			bool CurrentButtonStates[NumGamepadButtons] = { false };
			CurrentButtonStates[0] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_SOUTH);
			CurrentButtonStates[1] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_EAST);
			CurrentButtonStates[2] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_WEST);
			CurrentButtonStates[3] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_NORTH);
			CurrentButtonStates[4] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
			CurrentButtonStates[5] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
			CurrentButtonStates[6] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_START);
			CurrentButtonStates[7] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_BACK);
			CurrentButtonStates[8] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_LEFT_STICK);
			CurrentButtonStates[9] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_RIGHT_STICK);
			CurrentButtonStates[12] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_DPAD_UP);
			CurrentButtonStates[13] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
			CurrentButtonStates[14] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_DPAD_LEFT);
			CurrentButtonStates[15] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
			CurrentButtonStates[TouchpadClickButtonIndex] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_TOUCHPAD);
			CurrentButtonStates[PsButtonIndex] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_GUIDE);
			CurrentButtonStates[MicrophoneButtonIndex] = SDL_GetGamepadButton(ConnectedDevice.Gamepad, SDL_GAMEPAD_BUTTON_MISC1);

			const Sint16 LeftX = SDL_GetGamepadAxis(ConnectedDevice.Gamepad, SDL_GAMEPAD_AXIS_LEFTX);
			const Sint16 LeftY = SDL_GetGamepadAxis(ConnectedDevice.Gamepad, SDL_GAMEPAD_AXIS_LEFTY);
			const Sint16 RightX = SDL_GetGamepadAxis(ConnectedDevice.Gamepad, SDL_GAMEPAD_AXIS_RIGHTX);
			const Sint16 RightY = SDL_GetGamepadAxis(ConnectedDevice.Gamepad, SDL_GAMEPAD_AXIS_RIGHTY);
			const Sint16 LeftTrigger = SDL_GetGamepadAxis(ConnectedDevice.Gamepad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
			const Sint16 RightTrigger = SDL_GetGamepadAxis(ConnectedDevice.Gamepad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);

			CurrentButtonStates[10] = NormalizeTriggerAxis(LeftTrigger) > TriggerThreshold;
			CurrentButtonStates[11] = NormalizeTriggerAxis(RightTrigger) > TriggerThreshold;
			CurrentButtonStates[16] = LeftY < -LeftStickDeadZone;
			CurrentButtonStates[17] = LeftY > LeftStickDeadZone;
			CurrentButtonStates[18] = LeftX < -LeftStickDeadZone;
			CurrentButtonStates[19] = LeftX > LeftStickDeadZone;
			CurrentButtonStates[20] = RightY < -RightStickDeadZone;
			CurrentButtonStates[21] = RightY > RightStickDeadZone;
			CurrentButtonStates[22] = RightX < -RightStickDeadZone;
			CurrentButtonStates[23] = RightX > RightStickDeadZone;

			SendAnalog(ConnectedDevice, FGamepadKeyNames::LeftAnalogX, LeftX, NormalizeSignedAxis(LeftX), ConnectedDevice.LeftXAnalog, LeftStickDeadZone);
			SendAnalog(ConnectedDevice, FGamepadKeyNames::LeftAnalogY, LeftY, -NormalizeSignedAxis(LeftY), ConnectedDevice.LeftYAnalog, LeftStickDeadZone);
			SendAnalog(ConnectedDevice, FGamepadKeyNames::RightAnalogX, RightX, NormalizeSignedAxis(RightX), ConnectedDevice.RightXAnalog, RightStickDeadZone);
			SendAnalog(ConnectedDevice, FGamepadKeyNames::RightAnalogY, RightY, -NormalizeSignedAxis(RightY), ConnectedDevice.RightYAnalog, RightStickDeadZone);
			SendAnalog(
				ConnectedDevice,
				FGamepadKeyNames::LeftTriggerAnalog,
				LeftTrigger,
				NormalizeTriggerAxis(LeftTrigger),
				ConnectedDevice.LeftTriggerAnalog,
				TriggerThreshold * 32767.0f);
			SendAnalog(
				ConnectedDevice,
				FGamepadKeyNames::RightTriggerAnalog,
				RightTrigger,
				NormalizeTriggerAxis(RightTrigger),
				ConnectedDevice.RightTriggerAnalog,
				TriggerThreshold * 32767.0f);
			SendTouchpadEvents(ConnectedDevice);
			SendSensors(ConnectedDevice);
			SendEdgeButtons(ConnectedDevice);

			const double CurrentTime = FPlatformTime::Seconds();
			for (int32 ButtonIndex = 0; ButtonIndex < NumGamepadButtons; ++ButtonIndex)
			{
				if (CurrentButtonStates[ButtonIndex] != ConnectedDevice.ButtonStates[ButtonIndex])
				{
					if (CurrentButtonStates[ButtonIndex])
					{
						MessageHandler->OnControllerButtonPressed(GamepadButtonKeys[ButtonIndex], ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, false);
						ConnectedDevice.NextRepeatTime[ButtonIndex] = CurrentTime + InitialButtonRepeatDelay;
					}
					else
					{
						MessageHandler->OnControllerButtonReleased(GamepadButtonKeys[ButtonIndex], ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, false);
					}
				}
				else if (CurrentButtonStates[ButtonIndex] && ConnectedDevice.NextRepeatTime[ButtonIndex] <= CurrentTime)
				{
					MessageHandler->OnControllerButtonPressed(GamepadButtonKeys[ButtonIndex], ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, true);
					ConnectedDevice.NextRepeatTime[ButtonIndex] = CurrentTime + ButtonRepeatDelay;
				}

				ConnectedDevice.ButtonStates[ButtonIndex] = CurrentButtonStates[ButtonIndex];
			}
		}

		void SendSensors(FConnectedDualSense& D)
		{
			if (!D.bAccelerometerEnabled && !D.bGyroscopeEnabled)
			{
				return;
			}
			float A[3] = {}, G[3] = {};
			const bool AO = !D.bAccelerometerEnabled || SDL_GetGamepadSensorData(D.Gamepad, SDL_SENSOR_ACCEL, A, 3);
			const bool GO = !D.bGyroscopeEnabled || SDL_GetGamepadSensorData(D.Gamepad, SDL_SENSOR_GYRO, G, 3);
			if (!AO || !GO)
			{
				if (!D.bSensorFailureLogged)
				{
					D.bSensorFailureLogged = true;
					UE_LOG(
						LogBertaDualSense,
						Warning,
						TEXT("SDL sensor poll failed for InputDeviceId %d: %s"),
						D.InputDeviceId.GetId(),
						UTF8_TO_TCHAR(SDL_GetError()));
				}
				return;
			}
			D.bSensorFailureLogged = false;
			MessageHandler->OnMotionDetected(
				FVector::ZeroVector,
				D.bGyroscopeEnabled ? FVector(G[0], G[1], G[2]) : FVector::ZeroVector,
				D.bAccelerometerEnabled ? FVector(A[0], A[1], A[2]) / 9.80665f : FVector::ZeroVector,
				FVector::ZeroVector,
				D.PlatformUserId,
				D.InputDeviceId);
		}

		void SendEdgeButtons(FConnectedDualSense& D)
		{
			if (D.ProductId != DualSenseEdgeProductId)
			{
				return;
			}
			const SDL_GamepadButton B[NumEdgeButtons] = {
				SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1,
				SDL_GAMEPAD_BUTTON_LEFT_PADDLE1,
				SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2,
				SDL_GAMEPAD_BUTTON_LEFT_PADDLE2
			};
			const double T = FPlatformTime::Seconds();
			for (int32 I = 0; I < NumEdgeButtons; ++I)
			{
				const bool Down = SDL_GetGamepadButton(D.Gamepad, B[I]);
				if (Down != D.EdgeButtonStates[I])
				{
					if (Down)
					{
						MessageHandler->OnControllerButtonPressed(EdgeButtonKeys[I], D.PlatformUserId, D.InputDeviceId, false);
						D.EdgeNextRepeatTime[I] = T + InitialButtonRepeatDelay;
					}
					else
					{
						MessageHandler->OnControllerButtonReleased(EdgeButtonKeys[I], D.PlatformUserId, D.InputDeviceId, false);
					}
				}
				else if (Down && D.EdgeNextRepeatTime[I] <= T)
				{
					MessageHandler->OnControllerButtonPressed(EdgeButtonKeys[I], D.PlatformUserId, D.InputDeviceId, true);
					D.EdgeNextRepeatTime[I] = T + ButtonRepeatDelay;
				}
				D.EdgeButtonStates[I] = Down;
			}
		}

		void SendAnalog(
			const FConnectedDualSense& ConnectedDevice,
			const FGamepadKeyNames::Type Key,
			const Sint16 NewRawValue,
			const float NewNormalizedValue,
			Sint16& PreviousRawValue,
			const float HeldThreshold)
		{
			if (PreviousRawValue != NewRawValue || FMath::Abs(static_cast<int32>(NewRawValue)) > HeldThreshold)
			{
				MessageHandler->OnControllerAnalog(Key, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, NewNormalizedValue);
			}
			PreviousRawValue = NewRawValue;
		}

		void SendTouchpadEvents(FConnectedDualSense& ConnectedDevice)
		{
			if (!ConnectedDevice.bHasTouchpad)
			{
				return;
			}

			struct FTouchpadFingerState
			{
				bool bDown;
				float X;
				float Y;
			};
			TArray<FTouchpadFingerState, TInlineAllocator<2>> Fingers;
			Fingers.SetNum(ConnectedDevice.TouchpadFingerCount);
			for (int32 FingerIndex = 0; FingerIndex < ConnectedDevice.TouchpadFingerCount; ++FingerIndex)
			{
				float Pressure = 0.0f;
				if (!SDL_GetGamepadTouchpadFinger(
						ConnectedDevice.Gamepad,
						0,
						FingerIndex,
						&Fingers[FingerIndex].bDown,
						&Fingers[FingerIndex].X,
						&Fingers[FingerIndex].Y,
						&Pressure))
				{
					if (!ConnectedDevice.bTouchpadQueryFailureLogged)
					{
						ConnectedDevice.bTouchpadQueryFailureLogged = true;
						UE_LOG(
							LogBertaDualSense,
							Warning,
							TEXT("SDL_GetGamepadTouchpadFinger failed for InputDeviceId %d: %s"),
							ConnectedDevice.InputDeviceId.GetId(),
							UTF8_TO_TCHAR(SDL_GetError()));
					}
					return;
				}
			}
			ConnectedDevice.bTouchpadQueryFailureLogged = false;

			if (ConnectedDevice.PrimaryTouchpadFinger == INDEX_NONE || !Fingers[ConnectedDevice.PrimaryTouchpadFinger].bDown)
			{
				ConnectedDevice.PrimaryTouchpadFinger = INDEX_NONE;
				for (int32 FingerIndex = 0; FingerIndex < Fingers.Num(); ++FingerIndex)
				{
					if (Fingers[FingerIndex].bDown)
					{
						ConnectedDevice.PrimaryTouchpadFinger = FingerIndex;
						break;
					}
				}
			}
			if (ConnectedDevice.SecondaryTouchpadFinger == ConnectedDevice.PrimaryTouchpadFinger
				|| ConnectedDevice.SecondaryTouchpadFinger == INDEX_NONE || !Fingers[ConnectedDevice.SecondaryTouchpadFinger].bDown)
			{
				ConnectedDevice.SecondaryTouchpadFinger = INDEX_NONE;
				for (int32 FingerIndex = 0; FingerIndex < Fingers.Num(); ++FingerIndex)
				{
					if (FingerIndex != ConnectedDevice.PrimaryTouchpadFinger && Fingers[FingerIndex].bDown)
					{
						ConnectedDevice.SecondaryTouchpadFinger = FingerIndex;
						break;
					}
				}
			}

			const bool bTouched = ConnectedDevice.PrimaryTouchpadFinger != INDEX_NONE;
			if (bTouched)
			{
				const FTouchpadFingerState& PrimaryFinger = Fingers[ConnectedDevice.PrimaryTouchpadFinger];
				if (!ConnectedDevice.bTouchpadTouched)
				{
					MessageHandler->OnControllerButtonPressed(FGamepadKeyNames::SpecialLeft_Touched, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, false);
				}
				if (!ConnectedDevice.bTouchpadTouched || PrimaryFinger.X != ConnectedDevice.TouchpadX)
				{
					MessageHandler->OnControllerAnalog(FGamepadKeyNames::SpecialLeft_X, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, PrimaryFinger.X);
				}
				if (!ConnectedDevice.bTouchpadTouched || PrimaryFinger.Y != ConnectedDevice.TouchpadY)
				{
					MessageHandler->OnControllerAnalog(FGamepadKeyNames::SpecialLeft_Y, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, PrimaryFinger.Y);
				}
				ConnectedDevice.TouchpadX = PrimaryFinger.X;
				ConnectedDevice.TouchpadY = PrimaryFinger.Y;
			}
			else if (ConnectedDevice.bTouchpadTouched)
			{
				MessageHandler->OnControllerButtonReleased(FGamepadKeyNames::SpecialLeft_Touched, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, false);
				MessageHandler->OnControllerAnalog(FGamepadKeyNames::SpecialLeft_X, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, 0.0f);
				MessageHandler->OnControllerAnalog(FGamepadKeyNames::SpecialLeft_Y, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, 0.0f);
				ConnectedDevice.TouchpadX = 0.0f;
				ConnectedDevice.TouchpadY = 0.0f;
			}
			ConnectedDevice.bTouchpadTouched = bTouched;

			const bool bTouchpad2Touched = ConnectedDevice.SecondaryTouchpadFinger != INDEX_NONE;
			if (bTouchpad2Touched)
			{
				const FTouchpadFingerState& SecondaryFinger = Fingers[ConnectedDevice.SecondaryTouchpadFinger];
				if (!ConnectedDevice.bTouchpad2Touched)
				{
					MessageHandler->OnControllerButtonPressed(
						Touchpad2TouchedKey,
						ConnectedDevice.PlatformUserId,
						ConnectedDevice.InputDeviceId,
						false);
				}
				if (!ConnectedDevice.bTouchpad2Touched || SecondaryFinger.X != ConnectedDevice.Touchpad2X)
				{
					MessageHandler->OnControllerAnalog(
						Touchpad2XKey,
						ConnectedDevice.PlatformUserId,
						ConnectedDevice.InputDeviceId,
						SecondaryFinger.X);
				}
				if (!ConnectedDevice.bTouchpad2Touched || SecondaryFinger.Y != ConnectedDevice.Touchpad2Y)
				{
					MessageHandler->OnControllerAnalog(
						Touchpad2YKey,
						ConnectedDevice.PlatformUserId,
						ConnectedDevice.InputDeviceId,
						SecondaryFinger.Y);
				}
				ConnectedDevice.Touchpad2X = SecondaryFinger.X;
				ConnectedDevice.Touchpad2Y = SecondaryFinger.Y;
			}
			else if (ConnectedDevice.bTouchpad2Touched)
			{
				MessageHandler->OnControllerButtonReleased(Touchpad2TouchedKey, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, false);
				MessageHandler->OnControllerAnalog(Touchpad2XKey, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, 0.0f);
				MessageHandler->OnControllerAnalog(Touchpad2YKey, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, 0.0f);
				ConnectedDevice.Touchpad2X = 0.0f;
				ConnectedDevice.Touchpad2Y = 0.0f;
			}
			ConnectedDevice.bTouchpad2Touched = bTouchpad2Touched;
		}

		void ConnectDevice(const SDL_JoystickID InstanceId, const Uint16 VendorId, const Uint16 ProductId)
		{
			const double OpenStartTime = FPlatformTime::Seconds();
			SDL_Gamepad* Gamepad = SDL_OpenGamepad(InstanceId);
			const double OpenDurationMilliseconds = (FPlatformTime::Seconds() - OpenStartTime) * 1000.0;
			if (!Gamepad)
			{
				if (OpenRetries.RecordFailure(InstanceId, FPlatformTime::Seconds()))
				{
					UE_LOG(
						LogBertaDualSense,
						Warning,
						TEXT("Failed to open DualSense SDL instance %u after %.3f ms; retrying while present: %s"),
						InstanceId,
						OpenDurationMilliseconds,
						UTF8_TO_TCHAR(SDL_GetError()));
				}
				return;
			}

			const SDL_JoystickID OpenedInstanceId = SDL_GetGamepadID(Gamepad);
			if (OpenedInstanceId != InstanceId)
			{
				SDL_CloseGamepad(Gamepad);
				if (OpenRetries.RecordFailure(InstanceId, FPlatformTime::Seconds()))
				{
					UE_LOG(LogBertaDualSense, Warning, TEXT("SDL opened DualSense instance %u as instance %u; retrying while present."), InstanceId, OpenedInstanceId);
				}
				return;
			}

			const FString Serial = ToUnrealString(SDL_GetGamepadSerial(Gamepad));
			const FInputDeviceId InputDeviceId = Serial.IsEmpty()
				? IPlatformInputDeviceMapper::Get().AllocateNewInputDeviceId()
				: PersistentDeviceIds.GetOrCreateDeviceId(Serial);
			IPlatformInputDeviceMapper& DeviceMapper = IPlatformInputDeviceMapper::Get();
			const FPlatformUserId PlatformUserId = DeviceMapper.GetPlatformUserForNewlyConnectedDevice();

			FInputDeviceDescriptor Descriptor;
			Descriptor.HardwareDeviceHandle = InputDeviceId;
			Descriptor.InputDeviceName = FName(TEXT("BertaDualSense"));
			Descriptor.HardwareDeviceIdentifier = GetHardwareDeviceIdentifier(ProductId);
			FInputDeviceRegistry::RegisterDevice(Descriptor);

			if (!ensure(DeviceMapper.Internal_MapInputDeviceToUser(InputDeviceId, PlatformUserId, EInputDeviceConnectionState::Connected)))
			{
				SDL_CloseGamepad(Gamepad);
				if (OpenRetries.RecordFailure(InstanceId, FPlatformTime::Seconds()))
				{
					UE_LOG(
						LogBertaDualSense,
						Warning,
						TEXT("Failed to map DualSense SDL instance %u to InputDeviceId %d; retrying while present."),
						InstanceId,
						InputDeviceId.GetId());
				}
				return;
			}

			OpenRetries.Forget(InstanceId);
			FConnectedDualSense& ConnectedDevice = ConnectedDevices.Add(InstanceId);
			ConnectedDevice.Gamepad = Gamepad;
			ConnectedDevice.InputDeviceId = InputDeviceId;
			ConnectedDevice.ProductId = ProductId;
			ConnectedDevice.PlatformUserId = PlatformUserId;
			ConnectedDevice.bSupportsAccelerometer = SDL_GamepadHasSensor(Gamepad, SDL_SENSOR_ACCEL);
			ConnectedDevice.bSupportsGyroscope = SDL_GamepadHasSensor(Gamepad, SDL_SENSOR_GYRO);
			ConnectedDevice.bAccelerometerEnabled = ConnectedDevice.bSupportsAccelerometer && SDL_SetGamepadSensorEnabled(Gamepad, SDL_SENSOR_ACCEL, true);
			ConnectedDevice.bGyroscopeEnabled = ConnectedDevice.bSupportsGyroscope && SDL_SetGamepadSensorEnabled(Gamepad, SDL_SENSOR_GYRO, true);

			const SDL_PropertiesID GamepadProperties = SDL_GetGamepadProperties(Gamepad);
			ConnectedDevice.bSupportsRumble = SDL_GetBooleanProperty(GamepadProperties, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
			ConnectedDevice.bSupportsRgbLed = SDL_GetBooleanProperty(GamepadProperties, SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false);
			ConnectedDevice.bSupportsPlayerLed = SDL_GetBooleanProperty(GamepadProperties, SDL_PROP_GAMEPAD_CAP_PLAYER_LED_BOOLEAN, false);
			if (ConnectedDevice.bSupportsPlayerLed && !SDL_SetGamepadPlayerIndex(Gamepad, DeviceMapper.GetUserIndexForPlatformUser(PlatformUserId)))
			{
				UE_LOG(LogBertaDualSense, Warning, TEXT("SDL_SetGamepadPlayerIndex failed for InputDeviceId %d: %s"), InputDeviceId.GetId(), UTF8_TO_TCHAR(SDL_GetError()));
			}
			ConnectedDevice.bHasTouchpad = SDL_GetNumGamepadTouchpads(Gamepad) > 0;
			if (ConnectedDevice.bHasTouchpad)
			{
				ConnectedDevice.TouchpadFingerCount = SDL_GetNumGamepadTouchpadFingers(Gamepad, 0);
				ConnectedDevice.bHasTouchpad = ConnectedDevice.TouchpadFingerCount > 0;
			}
			UE_LOG(
				LogBertaDualSense,
				Log,
				TEXT("Connected %s (SDL instance %u, VID=%04X PID=%04X, Serial='%s', Path='%s') as InputDeviceId %d for PlatformUserId %d; SDL_OpenGamepad took %.3f ms."),
				*ToUnrealString(SDL_GetGamepadName(Gamepad)),
				InstanceId,
				VendorId,
				ProductId,
				*Serial,
				*ToUnrealString(SDL_GetGamepadPath(Gamepad)),
				InputDeviceId.GetId(),
				PlatformUserId.GetInternalId(),
				OpenDurationMilliseconds);
		}

		void DisconnectDevice(const SDL_JoystickID InstanceId, FConnectedDualSense& ConnectedDevice)
		{
			FlushInputState(ConnectedDevice);
			FlushTouchpadState(ConnectedDevice);
			FlushEdgeButtons(ConnectedDevice);
			ClearAdvancedEffects(ConnectedDevice);
			StopRumble(ConnectedDevice);
			if (ConnectedDevice.bAccelerometerEnabled)
			{
				SDL_SetGamepadSensorEnabled(ConnectedDevice.Gamepad, SDL_SENSOR_ACCEL, false);
			}
			if (ConnectedDevice.bGyroscopeEnabled)
			{
				SDL_SetGamepadSensorEnabled(ConnectedDevice.Gamepad, SDL_SENSOR_GYRO, false);
			}
			if (ConnectedDevice.bSupportsPlayerLed)
			{
				SDL_SetGamepadPlayerIndex(ConnectedDevice.Gamepad, -1);
			}

			IPlatformInputDeviceMapper& DeviceMapper = IPlatformInputDeviceMapper::Get();
			DeviceMapper.Internal_MapInputDeviceToUser(
				ConnectedDevice.InputDeviceId,
				DeviceMapper.GetUserForUnpairedInputDevices(),
				EInputDeviceConnectionState::Disconnected);
			SDL_CloseGamepad(ConnectedDevice.Gamepad);
			UE_LOG(LogBertaDualSense, Log, TEXT("Disconnected DualSense SDL instance %u from InputDeviceId %d."), InstanceId, ConnectedDevice.InputDeviceId.GetId());
		}

		void FlushEdgeButtons(FConnectedDualSense& D)
		{
			for (int32 I = 0; I < NumEdgeButtons; ++I)
			{
				if (D.EdgeButtonStates[I])
				{
					MessageHandler->OnControllerButtonReleased(EdgeButtonKeys[I], D.PlatformUserId, D.InputDeviceId, false);
				}
				D.EdgeButtonStates[I] = false;
				D.EdgeNextRepeatTime[I] = 0.0;
			}
		}

		void ClearAdvancedEffects(FConnectedDualSense& D)
		{
			const bool L = D.bLeftTriggerEffectActive, R = D.bRightTriggerEffectActive;
			if (L)
			{
				ClearTrigger(D.LeftTriggerEffect);
				D.bLeftTriggerEffectActive = false;
			}
			if (R)
			{
				ClearTrigger(D.RightTriggerEffect);
				D.bRightTriggerEffectActive = false;
			}
			if (L || R || D.bMicrophoneLedOn)
			{
				D.bMicrophoneLedOn = false;
				SendPs5Effects(D, L, R, true);
			}
		}

		void FlushTouchpadState(FConnectedDualSense& ConnectedDevice)
		{
			if (ConnectedDevice.bTouchpadTouched)
			{
				MessageHandler->OnControllerButtonReleased(FGamepadKeyNames::SpecialLeft_Touched, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, false);
				MessageHandler->OnControllerAnalog(FGamepadKeyNames::SpecialLeft_X, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, 0.0f);
				MessageHandler->OnControllerAnalog(FGamepadKeyNames::SpecialLeft_Y, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, 0.0f);
			}
			if (ConnectedDevice.bTouchpad2Touched)
			{
				MessageHandler->OnControllerButtonReleased(Touchpad2TouchedKey, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, false);
				MessageHandler->OnControllerAnalog(Touchpad2XKey, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, 0.0f);
				MessageHandler->OnControllerAnalog(Touchpad2YKey, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, 0.0f);
			}
			ConnectedDevice.PrimaryTouchpadFinger = INDEX_NONE;
			ConnectedDevice.SecondaryTouchpadFinger = INDEX_NONE;
			ConnectedDevice.bTouchpadTouched = false;
			ConnectedDevice.bTouchpad2Touched = false;
			ConnectedDevice.TouchpadX = 0.0f;
			ConnectedDevice.TouchpadY = 0.0f;
			ConnectedDevice.Touchpad2X = 0.0f;
			ConnectedDevice.Touchpad2Y = 0.0f;
			ConnectedDevice.bTouchpadQueryFailureLogged = false;
		}

		void StopRumble(FConnectedDualSense& ConnectedDevice)
		{
			const bool bRumbleWasActive = ConnectedDevice.ForceFeedback.LeftLarge != 0.0f || ConnectedDevice.ForceFeedback.LeftSmall != 0.0f
				|| ConnectedDevice.ForceFeedback.RightLarge != 0.0f || ConnectedDevice.ForceFeedback.RightSmall != 0.0f;
			ConnectedDevice.ForceFeedback = FForceFeedbackValues();
			if (ConnectedDevice.bSupportsRumble && bRumbleWasActive)
			{
				ApplyRumble(ConnectedDevice);
			}
			ConnectedDevice.bRumbleFailureLogged = false;
		}

		void FlushInputState(FConnectedDualSense& ConnectedDevice)
		{
			for (int32 ButtonIndex = 0; ButtonIndex < NumGamepadButtons; ++ButtonIndex)
			{
				if (ConnectedDevice.ButtonStates[ButtonIndex])
				{
					MessageHandler->OnControllerButtonReleased(GamepadButtonKeys[ButtonIndex], ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, false);
				}
				ConnectedDevice.ButtonStates[ButtonIndex] = false;
				ConnectedDevice.NextRepeatTime[ButtonIndex] = 0.0;
			}

			FlushAnalog(FGamepadKeyNames::LeftAnalogX, ConnectedDevice, ConnectedDevice.LeftXAnalog);
			FlushAnalog(FGamepadKeyNames::LeftAnalogY, ConnectedDevice, ConnectedDevice.LeftYAnalog);
			FlushAnalog(FGamepadKeyNames::RightAnalogX, ConnectedDevice, ConnectedDevice.RightXAnalog);
			FlushAnalog(FGamepadKeyNames::RightAnalogY, ConnectedDevice, ConnectedDevice.RightYAnalog);
			FlushAnalog(FGamepadKeyNames::LeftTriggerAnalog, ConnectedDevice, ConnectedDevice.LeftTriggerAnalog);
			FlushAnalog(FGamepadKeyNames::RightTriggerAnalog, ConnectedDevice, ConnectedDevice.RightTriggerAnalog);
		}

		void FlushAnalog(const FGamepadKeyNames::Type Key, const FConnectedDualSense& ConnectedDevice, Sint16& PreviousRawValue)
		{
			if (PreviousRawValue != 0)
			{
				MessageHandler->OnControllerAnalog(Key, ConnectedDevice.PlatformUserId, ConnectedDevice.InputDeviceId, 0.0f);
			}
			PreviousRawValue = 0;
		}

		void DisconnectAllDevices()
		{
			for (TPair<SDL_JoystickID, FConnectedDualSense>& Pair : ConnectedDevices)
			{
				DisconnectDevice(Pair.Key, Pair.Value);
			}
			ConnectedDevices.Empty();
		}

		static void RemoveNoLongerPresent(TSet<SDL_JoystickID>& InstanceIds, const TSet<SDL_JoystickID>& PresentGamepads)
		{
			for (auto It = InstanceIds.CreateIterator(); It; ++It)
			{
				if (!PresentGamepads.Contains(*It))
				{
					It.RemoveCurrent();
				}
			}
		}

		TSharedRef<FGenericApplicationMessageHandler> MessageHandler;
		TInputDeviceMap<FString> PersistentDeviceIds;
		TMap<SDL_JoystickID, FConnectedDualSense> ConnectedDevices;
		FOpenRetryPolicy OpenRetries;
		TSet<SDL_JoystickID> UnavailableIdentityLogged;
		float InitialButtonRepeatDelay = 0.2f;
		float ButtonRepeatDelay = 0.1f;
		bool bGamepadEnumerationFailureLogged = false;
		bool bShutdown = false;
};

void FBertaDualSenseModule::StartupModule()
{
	EKeys::AddKey(FKeyDetails(FName(TEXT("BertaDualSense_Edge_RightPaddle")),FText::FromString(TEXT("DualSense Edge Right Paddle")),FKeyDetails::GamepadKey));
	EKeys::AddKey(FKeyDetails(FName(TEXT("BertaDualSense_Edge_LeftPaddle")),FText::FromString(TEXT("DualSense Edge Left Paddle")),FKeyDetails::GamepadKey));
	EKeys::AddKey(FKeyDetails(FName(TEXT("BertaDualSense_Edge_RightFn")),FText::FromString(TEXT("DualSense Edge Right Fn")),FKeyDetails::GamepadKey));
	EKeys::AddKey(FKeyDetails(FName(TEXT("BertaDualSense_Edge_LeftFn")),FText::FromString(TEXT("DualSense Edge Left Fn")),FKeyDetails::GamepadKey));
	EKeys::AddKey(FKeyDetails(FName(TEXT("BertaDualSense_TouchpadClick")),FText::FromString(TEXT("DualSense Touchpad Click")),FKeyDetails::GamepadKey));
	EKeys::AddKey(FKeyDetails(FName(TEXT("BertaDualSense_PSButton")),FText::FromString(TEXT("DualSense PS Button")),FKeyDetails::GamepadKey));
	EKeys::AddKey(FKeyDetails(FName(TEXT("BertaDualSense_MicrophoneButton")),FText::FromString(TEXT("DualSense Microphone Button")),FKeyDetails::GamepadKey));
	EKeys::AddKey(FKeyDetails(Touchpad2XKey,FText::FromString(TEXT("DualSense Touchpad 2 X")),FKeyDetails::GamepadKey|FKeyDetails::Axis1D));
	EKeys::AddKey(FKeyDetails(Touchpad2YKey,FText::FromString(TEXT("DualSense Touchpad 2 Y")),FKeyDetails::GamepadKey|FKeyDetails::Axis1D));
	EKeys::AddKey(FKeyDetails(Touchpad2TouchedKey,FText::FromString(TEXT("DualSense Touchpad 2 Touched")),FKeyDetails::GamepadKey));
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("BertaDualSense"));
	if (!Plugin)
	{
		UE_LOG(LogBertaDualSense, Error, TEXT("Failed to find the BertaDualSense plugin while resolving SDL3.dll."));
		return;
	}

	const FString SDL3DllPath = FPaths::Combine(Plugin->GetBaseDir(), TEXT("Binaries/ThirdParty/SDL3/Win64/SDL3.dll"));
	SDL3DllHandle = FPlatformProcess::GetDllHandle(*SDL3DllPath);
	if (!SDL3DllHandle)
	{
		UE_LOG(LogBertaDualSense, Error, TEXT("Failed to load BertaDualSense SDL3.dll from %s."), *SDL3DllPath);
		return;
	}

	const int LinkedSDLVersion = SDL_GetVersion();
	UE_LOG(
		LogBertaDualSense,
		Log,
		TEXT("Loaded SDL3 %d.%d.%d from %s."),
		SDL_VERSIONNUM_MAJOR(LinkedSDLVersion),
		SDL_VERSIONNUM_MINOR(LinkedSDLVersion),
		SDL_VERSIONNUM_MICRO(LinkedSDLVersion),
		*SDL3DllPath);

	bSDLGamepadSubsystemInitialized = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
	if (!bSDLGamepadSubsystemInitialized)
	{
		UE_LOG(LogBertaDualSense, Error, TEXT("Failed to initialize SDL gamepad subsystem: %s"), UTF8_TO_TCHAR(SDL_GetError()));
		return;
	}

	SDL_SetGamepadEventsEnabled(false);

	IInputDeviceModule::StartupModule();
	bInputDeviceModularFeatureRegistered = true;
	EnginePreExitHandle = FCoreDelegates::OnEnginePreExit.AddRaw(this, &FBertaDualSenseModule::HandleEnginePreExit);

	UE_LOG(LogBertaDualSense, Log, TEXT("Initialized SDL gamepad subsystem with gamepad events disabled."));
}

void FBertaDualSenseModule::ShutdownModule()
{
	if (bInputDeviceModularFeatureRegistered)
	{
		IModularFeatures::Get().UnregisterModularFeature(GetModularFeatureName(), this);
		bInputDeviceModularFeatureRegistered = false;
	}

	if (EnginePreExitHandle.IsValid())
	{
		FCoreDelegates::OnEnginePreExit.Remove(EnginePreExitHandle);
		EnginePreExitHandle.Reset();
	}

	ShutdownInputDevices();
	CreatedInputDevices.Empty();

	if (bSDLGamepadSubsystemInitialized)
	{
		SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
		bSDLGamepadSubsystemInitialized = false;
		UE_LOG(LogBertaDualSense, Log, TEXT("Shut down SDL gamepad subsystem."));
	}

	if (SDL3DllHandle)
	{
		FPlatformProcess::FreeDllHandle(SDL3DllHandle);
		SDL3DllHandle = nullptr;
	}
}

void FBertaDualSenseModule::HandleEnginePreExit()
{
	UE_LOG(LogBertaDualSense, Log, TEXT("Beginning BertaDualSense pre-exit input-device shutdown."));
	ShutdownInputDevices();
	UE_LOG(LogBertaDualSense, Log, TEXT("Completed BertaDualSense pre-exit input-device shutdown."));
}

void FBertaDualSenseModule::ShutdownInputDevices()
{
	for (const TWeakPtr<FBertaDualSenseInputDevice>& InputDevice : CreatedInputDevices)
	{
		if (const TSharedPtr<FBertaDualSenseInputDevice> PinnedInputDevice = InputDevice.Pin())
		{
			PinnedInputDevice->Shutdown();
		}
	}

	CreatedInputDevices.RemoveAll([](const TWeakPtr<FBertaDualSenseInputDevice>& InputDevice)
	{
		return !InputDevice.IsValid();
	});
}

TSharedPtr<IInputDevice> FBertaDualSenseModule::CreateInputDevice(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
{
	if (!bSDLGamepadSubsystemInitialized)
	{
		return nullptr;
	}

	CreatedInputDevices.RemoveAll([](const TWeakPtr<FBertaDualSenseInputDevice>& InputDevice)
	{
		return !InputDevice.IsValid();
	});

	const TSharedRef<FBertaDualSenseInputDevice> InputDevice = MakeShared<FBertaDualSenseInputDevice>(InMessageHandler);
	CreatedInputDevices.Add(InputDevice);
	return InputDevice;
}

void FBertaDualSenseModule::SetMicrophoneLed(int32 ControllerId, bool bEnabled)
{
	for (const TWeakPtr<FBertaDualSenseInputDevice>& Weak : CreatedInputDevices)
	{
		if (const TSharedPtr<FBertaDualSenseInputDevice> Device = Weak.Pin())
		{
			Device->SetMicrophoneLed(ControllerId, bEnabled);
		}
	}
}

void FBertaDualSenseModule::GetConnectedDevices(TArray<FBertaDualSenseDeviceInfo>& OutDevices) const
{
	OutDevices.Reset();
	for (const TWeakPtr<FBertaDualSenseInputDevice>& Weak : CreatedInputDevices)
	{
		if (const TSharedPtr<FBertaDualSenseInputDevice> Device = Weak.Pin())
		{
			Device->AppendConnectedDevices(OutDevices);
		}
	}
	OutDevices.Sort(
		[](const FBertaDualSenseDeviceInfo& A, const FBertaDualSenseDeviceInfo& B)
		{
			return A.Device.DeviceId < B.Device.DeviceId;
		});
}

void FBertaDualSenseModule::GetDevicesForControllerId(int32 ControllerId, TArray<FBertaDualSenseDeviceInfo>& OutDevices) const
{
	OutDevices.Reset();
	for (const TWeakPtr<FBertaDualSenseInputDevice>& Weak : CreatedInputDevices)
	{
		if (const TSharedPtr<FBertaDualSenseInputDevice> Device = Weak.Pin())
		{
			OutDevices.Append(Device->GetConnectedDevicesForControllerId(ControllerId));
		}
	}
	OutDevices.Sort(
		[](const FBertaDualSenseDeviceInfo& A, const FBertaDualSenseDeviceInfo& B)
		{
			return A.Device.DeviceId < B.Device.DeviceId;
		});
}

bool FBertaDualSenseModule::GetDeviceInfo(const FBertaDualSenseDeviceHandle& Device, FBertaDualSenseDeviceInfo& OutInfo) const
{
	for (const TWeakPtr<FBertaDualSenseInputDevice>& Weak : CreatedInputDevices)
	{
		if (const TSharedPtr<FBertaDualSenseInputDevice> Input = Weak.Pin())
		{
			if (Input->GetDeviceInfo(Device, OutInfo))
			{
				return true;
			}
		}
	}
	OutInfo = {};
	return false;
}

bool FBertaDualSenseModule::IsDeviceConnected(const FBertaDualSenseDeviceHandle& Device) const
{
	FBertaDualSenseDeviceInfo Info;
	return GetDeviceInfo(Device, Info);
}

bool FBertaDualSenseModule::SetLightColorForDevice(const FBertaDualSenseDeviceHandle& Device, FColor Color)
{
	for (const TWeakPtr<FBertaDualSenseInputDevice>& Weak : CreatedInputDevices)
	{
		if (const TSharedPtr<FBertaDualSenseInputDevice> Input = Weak.Pin())
		{
			if (Input->IsDeviceConnected(Device))
			{
				return Input->SetLightColorForDevice(Device, Color);
			}
		}
	}
	return false;
}

bool FBertaDualSenseModule::ResetLightColorForDevice(const FBertaDualSenseDeviceHandle& Device)
{
	return SetLightColorForDevice(Device, FColor::Black);
}

bool FBertaDualSenseModule::SetMicrophoneLedForDevice(const FBertaDualSenseDeviceHandle& Device, bool bEnabled)
{
	for (const TWeakPtr<FBertaDualSenseInputDevice>& Weak : CreatedInputDevices)
	{
		if (const TSharedPtr<FBertaDualSenseInputDevice> Input = Weak.Pin())
		{
			if (Input->IsDeviceConnected(Device))
			{
				return Input->SetMicrophoneLedForDevice(Device, bEnabled);
			}
		}
	}
	return false;
}

IMPLEMENT_MODULE(FBertaDualSenseModule, BertaDualSense)

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBertaDualSenseOpenRetryTest,
	"BertaDualSense.Connection.OpenRetryPolicy",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBertaDualSenseOpenRetryTest::RunTest(const FString& Parameters)
{
	FOpenRetryPolicy Retries;
	constexpr SDL_JoystickID FirstId = 10;
	constexpr SDL_JoystickID SecondId = 11;
	constexpr double StartSeconds = 100.0;

	TestTrue(TEXT("First attempt is immediate"), Retries.CanAttempt(FirstId, StartSeconds));
	TestTrue(TEXT("First failure is logged"), Retries.RecordFailure(FirstId, StartSeconds));
	TestFalse(TEXT("Retry is blocked before deadline"), Retries.CanAttempt(FirstId, StartSeconds + OpenRetryCooldownSeconds - 0.001));
	TestTrue(TEXT("Other IDs remain eligible"), Retries.CanAttempt(SecondId, StartSeconds));
	TestTrue(TEXT("Retry is allowed at deadline"), Retries.CanAttempt(FirstId, StartSeconds + OpenRetryCooldownSeconds));
	TestFalse(TEXT("Repeated failure does not log again"), Retries.RecordFailure(FirstId, StartSeconds + OpenRetryCooldownSeconds));
	TestFalse(TEXT("Second failure starts another cooldown"), Retries.CanAttempt(FirstId, StartSeconds + 2.0 * OpenRetryCooldownSeconds - 0.001));
	TestTrue(TEXT("Second cooldown expires"), Retries.CanAttempt(FirstId, StartSeconds + 2.0 * OpenRetryCooldownSeconds));

	Retries.Forget(FirstId);
	TestTrue(TEXT("Success clears retry state"), Retries.CanAttempt(FirstId, StartSeconds));
	Retries.RecordFailure(FirstId, StartSeconds);
	Retries.RecordFailure(SecondId, StartSeconds);
	TSet<SDL_JoystickID> PresentGamepads;
	PresentGamepads.Add(SecondId);
	Retries.RemoveNoLongerPresent(PresentGamepads);
	TestTrue(TEXT("Removal clears retry state"), Retries.CanAttempt(FirstId, StartSeconds));
	TestFalse(TEXT("Present ID retains its cooldown"), Retries.CanAttempt(SecondId, StartSeconds));
	Retries.Reset();
	TestTrue(TEXT("Shutdown clears retry state"), Retries.CanAttempt(SecondId, StartSeconds));
	return true;
}

namespace
{
	class FRecordingMessageHandler final : public FGenericApplicationMessageHandler
	{
	public:
		virtual bool OnControllerButtonPressed(FGamepadKeyNames::Type Key, FPlatformUserId, FInputDeviceId, bool bRepeat) override
		{
			if (!bRepeat)
			{
				Pressed.Add(Key);
			}
			return true;
		}

		virtual bool OnControllerButtonReleased(FGamepadKeyNames::Type Key, FPlatformUserId, FInputDeviceId, bool) override
		{
			Released.Add(Key);
			return true;
		}

		virtual bool OnControllerAnalog(FGamepadKeyNames::Type Key, FPlatformUserId, FInputDeviceId, float Value) override
		{
			Analog.Add(Key, Value);
			return true;
		}

		TArray<FName> Pressed;
		TArray<FName> Released;
		TMap<FName, float> Analog;
	};

	/** SDL software controller that identifies as a DualSense and records what the plugin sends to it. */
	struct FVirtualDualSense
	{
		explicit FVirtualDualSense(const Uint16 ProductId)
		{
			static constexpr SDL_VirtualJoystickTouchpadDesc Touchpad = { 2, {} };
			SDL_VirtualJoystickDesc Description;
			SDL_INIT_INTERFACE(&Description);
			Description.type = SDL_JOYSTICK_TYPE_GAMEPAD;
			Description.vendor_id = SonyVendorId;
			Description.product_id = ProductId;
			Description.naxes = SDL_GAMEPAD_AXIS_COUNT;
			Description.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
			Description.ntouchpads = 1;
			Description.touchpads = &Touchpad;
			Description.name = "Berta Virtual DualSense";
			Description.userdata = this;
			Description.Rumble = [](void* UserData, const Uint16 Low, const Uint16 High)
			{
				FVirtualDualSense& Self = *static_cast<FVirtualDualSense*>(UserData);
				Self.LowRumble = Low;
				Self.HighRumble = High;
				return true;
			};
			Description.SetLED = [](void* UserData, const Uint8 Red, const Uint8 Green, const Uint8 Blue)
			{
				static_cast<FVirtualDualSense*>(UserData)->Light = FColor(Red, Green, Blue);
				return true;
			};
			Description.SendEffect = [](void* UserData, const void* Data, const int Size)
			{
				static_cast<FVirtualDualSense*>(UserData)->Effect = TArray<Uint8>(static_cast<const Uint8*>(Data), Size);
				return true;
			};
			InstanceId = SDL_AttachVirtualJoystick(&Description);
		}

		~FVirtualDualSense() { Detach(); }
		UE_NONCOPYABLE(FVirtualDualSense);

		void Detach()
		{
			if (InstanceId != 0)
			{
				SDL_DetachVirtualJoystick(InstanceId);
				InstanceId = 0;
			}
		}

		SDL_Joystick* GetJoystick() const { return SDL_GetJoystickFromID(InstanceId); }

		SDL_JoystickID InstanceId = 0;
		Uint16 LowRumble = 0;
		Uint16 HighRumble = 0;
		FColor Light = FColor::Black;
		TArray<Uint8> Effect;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBertaDualSenseVirtualInputTest,
	"BertaDualSense.VirtualController.Input",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBertaDualSenseVirtualInputTest::RunTest(const FString& Parameters)
{
	FVirtualDualSense Controller(DualSenseEdgeProductId);
	if (!TestTrue(TEXT("The virtual controller is attached"), Controller.InstanceId != 0))
	{
		return false;
	}

	const TSharedRef<FRecordingMessageHandler> Messages = MakeShared<FRecordingMessageHandler>();
	FBertaDualSenseInputDevice Device(Messages);
	Device.Tick(0.0f);
	SDL_Joystick* Joystick = Controller.GetJoystick();
	if (!TestNotNull(TEXT("The plugin opens the controller"), Joystick))
	{
		return false;
	}

	TArray<FBertaDualSenseDeviceInfo> Devices;
	Device.AppendConnectedDevices(Devices);
	const FBertaDualSenseDeviceInfo* Info = Devices.FindByPredicate([](const FBertaDualSenseDeviceInfo& Candidate)
	{
		return Candidate.Name == TEXT("Berta Virtual DualSense");
	});
	if (TestNotNull(TEXT("The controller is listed"), Info))
	{
		TestEqual(TEXT("The Edge model is recognized"), Info->Model, EBertaDualSenseModel::DualSenseEdge);
		TestTrue(TEXT("The touchpad is recognized"), Info->bHasTouchpad);
	}

	SDL_SetJoystickVirtualButton(Joystick, SDL_GAMEPAD_BUTTON_SOUTH, true);
	SDL_SetJoystickVirtualButton(Joystick, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, true);
	SDL_SetJoystickVirtualAxis(Joystick, SDL_GAMEPAD_AXIS_LEFTX, SDL_JOYSTICK_AXIS_MAX);
	SDL_SetJoystickVirtualAxis(Joystick, SDL_GAMEPAD_AXIS_LEFTY, SDL_JOYSTICK_AXIS_MAX);
	SDL_SetJoystickVirtualTouchpad(Joystick, 0, 0, true, 0.25f, 0.75f, 1.0f);
	Device.Tick(0.0f);
	Device.SendControllerEvents();
	TestTrue(TEXT("Cross is pressed"), Messages->Pressed.Contains(FGamepadKeyNames::FaceButtonBottom));
	TestTrue(TEXT("The Edge paddle is pressed"), Messages->Pressed.Contains(EdgeButtonKeys[0]));
	TestTrue(TEXT("The touchpad is touched"), Messages->Pressed.Contains(FGamepadKeyNames::SpecialLeft_Touched));
	TestFalse(TEXT("Circle is not pressed"), Messages->Pressed.Contains(FGamepadKeyNames::FaceButtonRight));
	TestEqual(TEXT("The left stick points right"), Messages->Analog.FindRef(FGamepadKeyNames::LeftAnalogX), 1.0f);
	TestEqual(TEXT("SDL's downward Y becomes negative in Unreal"), Messages->Analog.FindRef(FGamepadKeyNames::LeftAnalogY), -1.0f);

	// Disconnecting must release what is still held.
	Controller.Detach();
	Device.Tick(0.0f);
	TestTrue(TEXT("Cross is released on disconnect"), Messages->Released.Contains(FGamepadKeyNames::FaceButtonBottom));
	TestTrue(TEXT("The Edge paddle is released on disconnect"), Messages->Released.Contains(EdgeButtonKeys[0]));
	TestTrue(TEXT("The touchpad is released on disconnect"), Messages->Released.Contains(FGamepadKeyNames::SpecialLeft_Touched));
	TestEqual(TEXT("The left stick is centered on disconnect"), Messages->Analog.FindRef(FGamepadKeyNames::LeftAnalogX), 0.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBertaDualSenseVirtualOutputTest,
	"BertaDualSense.VirtualController.Output",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBertaDualSenseVirtualOutputTest::RunTest(const FString& Parameters)
{
	FVirtualDualSense Controller(DualSenseProductId);
	const TSharedRef<FRecordingMessageHandler> Messages = MakeShared<FRecordingMessageHandler>();
	FBertaDualSenseInputDevice Device(Messages);
	Device.Tick(0.0f);
	TArray<FBertaDualSenseDeviceInfo> Devices;
	Device.AppendConnectedDevices(Devices);
	const FBertaDualSenseDeviceInfo* Info = Devices.FindByPredicate([](const FBertaDualSenseDeviceInfo& Candidate)
	{
		return Candidate.Name == TEXT("Berta Virtual DualSense");
	});
	if (!TestNotNull(TEXT("The controller is listed"), Info))
	{
		return false;
	}

	TestTrue(TEXT("The light color is accepted"), Device.SetLightColorForDevice(Info->Device, FColor(10, 20, 30)));
	TestEqual(TEXT("The light color reaches the controller"), Controller.Light, FColor(10, 20, 30));

	TestTrue(TEXT("The microphone light is accepted"), Device.SetMicrophoneLedForDevice(Info->Device, true));
	if (TestEqual(TEXT("The full effect report is sent"), Controller.Effect.Num(), static_cast<int32>(sizeof(FPS5EffectsState))))
	{
		const FPS5EffectsState& Effect = *reinterpret_cast<const FPS5EffectsState*>(Controller.Effect.GetData());
		TestEqual(TEXT("Only the microphone light is enabled"), static_cast<int32>(Effect.EnableBits2), static_cast<int32>(EnableMicLight));
		TestEqual(TEXT("The microphone light is on"), static_cast<int32>(Effect.MicLightMode), 1);
		TestEqual(TEXT("The triggers are not changed"), static_cast<int32>(Effect.EnableBits1), 0);
	}

	Controller.Effect.Reset();
	Device.Shutdown();
	if (TestEqual(TEXT("Shutdown sends a final effect report"), Controller.Effect.Num(), static_cast<int32>(sizeof(FPS5EffectsState))))
	{
		const FPS5EffectsState& Effect = *reinterpret_cast<const FPS5EffectsState*>(Controller.Effect.GetData());
		TestEqual(TEXT("Shutdown turns the microphone light off"), static_cast<int32>(Effect.MicLightMode), 0);
	}
	return true;
}

#endif
