// SPDX-License-Identifier: MIT
#pragma once

#include <FEXCore/Utils/CompilerDefs.h>

#include <stdint.h>
#include <optional>

namespace FEXCore::Core {
struct CpuStateFrame;
struct InternalThreadState;
}

namespace FEXCore::ArchHelpers::Arm64 {
enum class UnalignedHandlerType {
  ///< Backpatch unaligned access to half-barrier based atomic.
  HalfBarrier,
  ///< Backpatch unaligned access to non-atomic.
  NonAtomic,
};

/**
 * @brief On ARM64 handles an unaligned memory access that the JIT has done.
 *
 * This is an OS agnostic handler where the frontend must provide FEXCore with the information necessary to know if this is safe.
 * This does not check if the PC is within a JIT code buffer, the frontend must provide that safety with `CPUBackend::IsAddressInCodeBuffer`.
 *
 * @param HandleType Type of TSO handling to use.
 * @param ProgramCounter The location in memory for the instruction that did the access
 * @param GPRs The array of GPRs from the signal context. This will be modified and the host context needs to be updated on signal return.
 *
 * @return Returns a value if the unaligned access has been handled with how many bytes to modify the host PC
 * by. FEXCore will return a positive or negative offset depending on internal handling.
 */
[[nodiscard]]
FEX_DEFAULT_VISIBILITY std::optional<int32_t> HandleUnalignedAccess(
  FEXCore::Core::InternalThreadState* Thread, UnalignedHandlerType HandleType, uintptr_t ProgramCounter, uint64_t* GPRs, bool IsJIT = true);

/**
 * @brief User-space fast-path helper for unaligned ARM64 LSE atomic instructions (CASAL/CASPAL/LD*AL/SWPAL).
 * Invoked from the JIT dispatcher trampoline without raising a kernel alignment fault.
 */
FEX_DEFAULT_VISIBILITY bool HandleUnalignedAtomicInstruction(
  FEXCore::Core::CpuStateFrame* Frame, uint64_t* GPRs, uint32_t Instr);
} // namespace FEXCore::ArchHelpers::Arm64
