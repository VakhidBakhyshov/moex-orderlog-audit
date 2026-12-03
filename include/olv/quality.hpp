/// @file quality.hpp
/// @brief Rule outcomes and per-event quality flags.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>
#include <utility>

namespace olv {

/// Result of the rule catalogue for one event. Nothing is dropped silently:
/// every event ends in exactly one of these four states.
enum class Outcome : std::uint8_t {
    Pass,        ///< Event is consistent and applied as is.
    Repair,      ///< Event applied after a deterministic, logged correction.
    Quarantine,  ///< Event cannot be applied but is kept for inspection.
    Reject,      ///< Event is invalid and not applied.
};

/// Bit flags attached to every output event.
enum QualityFlag : std::uint32_t {
    kNone = 0,
    kCrossedBook = 1u << 0,     ///< Best bid >= best ask after applying the event.
    kOverfill = 1u << 1,        ///< Fill volume exceeded the order's remaining volume.
    kUnknownOrder = 1u << 2,    ///< Cancel/fill for an order that is not in the book.
    kDuplicateOrder = 1u << 3,  ///< Add for an order number that is already live.
    kInvalidVolume = 1u << 4,   ///< Volume <= 0.
    kVolumeClamped = 1u << 5,   ///< Cancel volume exceeded remaining and was clamped.
    kLevelVolumeOverflow = 1u << 6,  ///< The aggregate at this price would exceed int64.
    kInvalidOrderFields = 1u << 7,   ///< Invalid order number, price, side or action.
    kOrderMismatch = 1u << 8,        ///< A cancel/fill disagrees with the live price or side.
    kCancelResidualMismatch = 1u << 9,  ///< Cancel understates the remaining visible order.
};

/// Stable names of output flags, in ascending bit order.
inline constexpr std::array<std::pair<QualityFlag, std::string_view>, 10> kQualityFlags{{
    {kCrossedBook, "crossed_book"},
    {kOverfill, "overfill"},
    {kUnknownOrder, "unknown_order"},
    {kDuplicateOrder, "duplicate_order"},
    {kInvalidVolume, "invalid_volume"},
    {kVolumeClamped, "volume_clamped"},
    {kLevelVolumeOverflow, "level_volume_overflow"},
    {kInvalidOrderFields, "invalid_order_fields"},
    {kOrderMismatch, "order_mismatch"},
    {kCancelResidualMismatch, "cancel_residual_mismatch"},
}};

/// Outcome plus accumulated flags for one event.
struct RuleResult {
    Outcome outcome = Outcome::Pass;
    std::uint32_t flags = kNone;
    /// Quantity added, cancelled or filled; zero for events that were not applied.
    std::int64_t applied_volume = 0;
};

/// Human-readable outcome name.
constexpr std::string_view to_string(Outcome o) {
    switch (o) {
        case Outcome::Pass: return "pass";
        case Outcome::Repair: return "repair";
        case Outcome::Quarantine: return "quarantine";
        case Outcome::Reject: return "reject";
    }
    return "unknown";
}

}  // namespace olv
