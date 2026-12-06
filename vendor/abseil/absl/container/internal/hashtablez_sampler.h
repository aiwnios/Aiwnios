// Copyright 2018 The Abseil Authors.
// Licensed under the Apache License, Version 2.0.
//
// AIWN: Minimal no-op HashtablezSampler stub. Aiwnios never enables SwissTable
// sampling (ABSL_INTERNAL_HASHTABLEZ_SAMPLE is undefined), so stubbing this
// header drops all dependencies on absl/time (cctz), absl/synchronization,
// absl/debugging, and absl/profiling even in non-LTO builds.

#ifndef ABSL_CONTAINER_INTERNAL_HASHTABLEZ_SAMPLER_H_
#define ABSL_CONTAINER_INTERNAL_HASHTABLEZ_SAMPLER_H_

#include <cstddef>
#include <cstdint>

#include "absl/base/config.h"
#include "absl/container/internal/container_memory.h"

namespace absl {
ABSL_NAMESPACE_BEGIN
namespace container_internal {

class HashtablezInfoHandle {
 public:
  explicit HashtablezInfoHandle() = default;
  explicit HashtablezInfoHandle(std::nullptr_t) {}

  inline void Unregister() {}
  inline bool IsSampled() const { return false; }
  inline void RecordStorageChanged(size_t /*size*/, size_t /*capacity*/) {}
  inline void RecordRehash(size_t /*total_probe_length*/) {}
  inline void RecordReservation(size_t /*target_capacity*/) {}
  inline void RecordClearedReservation() {}
  inline void RecordInsertMiss(size_t /*hash*/,
                               size_t /*distance_from_desired*/) {}
  inline void RecordErase() {}
  inline void RecordCompaction(size_t /*bytes*/) {}

  friend inline void swap(HashtablezInfoHandle& /*lhs*/,
                          HashtablezInfoHandle& /*rhs*/) {}
};

inline bool ShouldSampleNextTable() { return false; }

inline HashtablezInfoHandle ForcedTrySample(const HashtableTypeInfo& /*info*/) {
  return HashtablezInfoHandle(nullptr);
}

}  // namespace container_internal
ABSL_NAMESPACE_END
}  // namespace absl

#endif  // ABSL_CONTAINER_INTERNAL_HASHTABLEZ_SAMPLER_H_
