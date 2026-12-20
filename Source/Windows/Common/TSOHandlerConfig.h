// SPDX-License-Identifier: MIT
#pragma once

#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Config/Config.h>
#include <FEXCore/Utils/ArchHelpers/Arm64.h>
#include <FEXCore/Utils/LogManager.h>

#include "Windows/Common/FEXUnixLib.h"

#include <atomic>
#include <cstdint>

namespace FEX::Windows {
enum class HardwareTSOMode : uint8_t {
  Unprobed = 0,
  DisabledByConfig = 1,
  HardwareEnabled = 2,
  SoftwareFallback = 3,
};

struct HardwareTSOProcessState {
  std::atomic<uint8_t> Mode {static_cast<uint8_t>(HardwareTSOMode::Unprobed)};

  HardwareTSOMode GetMode() const {
    return static_cast<HardwareTSOMode>(Mode.load(std::memory_order_acquire));
  }

  template<typename EnableFn>
  HardwareTSOMode ConfigureForProcess(bool TSOEnabled, EnableFn&& TryEnable) {
    if (!TSOEnabled) {
      Mode.store(static_cast<uint8_t>(HardwareTSOMode::DisabledByConfig), std::memory_order_release);
      return HardwareTSOMode::DisabledByConfig;
    }

    if (TryEnable()) {
      Mode.store(static_cast<uint8_t>(HardwareTSOMode::HardwareEnabled), std::memory_order_release);
      return HardwareTSOMode::HardwareEnabled;
    }

    Mode.store(static_cast<uint8_t>(HardwareTSOMode::SoftwareFallback), std::memory_order_release);
    return HardwareTSOMode::SoftwareFallback;
  }

  template<typename EnableFn>
  bool EnsureForGuestThread(bool ContextSupportsHardwareTSO, EnableFn&& TryEnable) const {
    if (!ContextSupportsHardwareTSO) {
      return true;
    }

    return TryEnable();
  }
};

class TSOHandlerConfig final {
public:
  static void ConfigureProcessHardwareTSO(FEXCore::HostFeatures& HostFeatures) {
    FEX_CONFIG_OPT(TSOEnabled, TSOENABLED);
    const auto Mode = ProcessHardwareTSO.ConfigureForProcess(TSOEnabled(), FEX::Windows::UnixLib::TryEnableHardwareTSO);
    if (Mode == HardwareTSOMode::HardwareEnabled) {
      HostFeatures.SupportsHardwareTSO = true;
      LogMan::Msg::IFmt("FEX: Hardware TSO enabled!");
    } else if (Mode == HardwareTSOMode::SoftwareFallback) {
      HostFeatures.SupportsHardwareTSO = false;
      LogMan::Msg::IFmt("FEX: Hardware TSO unavailable; falling back to software TSO");
    }
  }

  static void EnableHardwareTSOForCurrentThread(const FEXCore::Context::Context* CTX) {
    if (!CTX || !CTX->IsHardwareTSOSupported()) {
      return;
    }

    if (!ProcessHardwareTSO.EnsureForGuestThread(true, FEX::Windows::UnixLib::TryEnableHardwareTSO)) {
      ERROR_AND_DIE_FMT("FEX: Failed to enable hardware TSO on guest thread");
    }
  }

  TSOHandlerConfig(FEXCore::Context::Context& CTX) {
    if (HalfBarrierTSOEnabled()) {
      UnalignedHandlerType = FEXCore::ArchHelpers::Arm64::UnalignedHandlerType::HalfBarrier;
    } else {
      UnalignedHandlerType = FEXCore::ArchHelpers::Arm64::UnalignedHandlerType::NonAtomic;
    }

    if (!CTX.IsHardwareTSOSupported() && ProcessHardwareTSO.GetMode() == HardwareTSOMode::Unprobed) {
      if (ProcessHardwareTSO.ConfigureForProcess(TSOEnabled(), FEX::Windows::UnixLib::TryEnableHardwareTSO) ==
          HardwareTSOMode::HardwareEnabled) {
        CTX.SetHardwareTSOSupport(true);
        LogMan::Msg::IFmt("FEX: Hardware TSO enabled!");
      }
    }

    uint64_t Flags = (StrictInProcessSplitLocks() ? FEX_UNALIGN_ATOMIC_STRICT_SPLIT_LOCKS : 0) |
                     (KernelUnalignedAtomicBackpatching() ? FEX_UNALIGN_ATOMIC_BACKPATCH : 0) | FEX_UNALIGN_ATOMIC_EMULATE;

    if (UnixLib::SetKernelUnalignedAtomicControl(Flags)) {
      LogMan::Msg::IFmt("FEX: Kernel unaligned atomics enabled!");
    }
  }

  FEXCore::ArchHelpers::Arm64::UnalignedHandlerType GetUnalignedHandlerType() const {
    return UnalignedHandlerType;
  }

private:
  static inline HardwareTSOProcessState ProcessHardwareTSO {};

  FEX_CONFIG_OPT(TSOEnabled, TSOENABLED);
  FEX_CONFIG_OPT(HalfBarrierTSOEnabled, HALFBARRIERTSOENABLED);
  FEX_CONFIG_OPT(StrictInProcessSplitLocks, STRICTINPROCESSSPLITLOCKS);
  FEX_CONFIG_OPT(KernelUnalignedAtomicBackpatching, KERNELUNALIGNEDATOMICBACKPATCHING);

  FEXCore::ArchHelpers::Arm64::UnalignedHandlerType UnalignedHandlerType {FEXCore::ArchHelpers::Arm64::UnalignedHandlerType::HalfBarrier};
};
} // namespace FEX::Windows
