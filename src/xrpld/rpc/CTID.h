#pragma once

#include <bit>
#include <charconv>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace xrpl::rpc {

/**
 * The parts of a CTID (Concise Transaction ID).
 *
 * A CTID identifies a transaction by where it is, rather than by its hash:
 * the ledger that holds it, its index within that ledger, and the network
 * the ledger belongs to.
 *
 * It is a 64-bit value: a 4-bit marker, then the ledger sequence in the
 * rest of the upper 32 bits, then the transaction index and the network ID
 * in 16 bits each.
 *
 * @see https://github.com/XRPLF/XRPL-Standards/discussions/34
 */
struct CTID
{
    std::uint32_t ledgerSeq;
    std::uint16_t txnIndex;
    std::uint16_t networkID;

    [[nodiscard]] friend constexpr bool
    operator==(CTID, CTID) noexcept = default;
};

namespace ctid {

/**
 * A CTID given as a number.
 *
 * This is the parameter type of the numeric decodeCTID. Callers do not name
 * it: they pass an integer, and the converting constructors decide at compile
 * time whether that integer is acceptable.
 *
 *  - An unsigned integer is accepted, whether or not it is a constant.
 *  - A signed integer is accepted only if it is a constant that is not
 *    negative.
 *  - bool, the character types and the floating-point types are rejected.
 */
struct Value
{
    std::uint64_t value;

    /**
     * Accepts an unsigned integer.
     *
     * @param v The CTID.
     */
    template <std::unsigned_integral T>
        requires(
            !std::same_as<T, bool> && !std::same_as<T, char> && !std::same_as<T, wchar_t> &&
            !std::same_as<T, char8_t> && !std::same_as<T, char16_t> && !std::same_as<T, char32_t>)
    constexpr Value(T v) noexcept : value{v}
    {
    }

    /**
     * Accepts a signed integer constant that is not negative.
     *
     * Of the types the other constructor excludes, only char and wchar_t can
     * be signed, so they are the only ones that need excluding here.
     *
     * @param v The CTID.
     */
    template <std::signed_integral T>
        requires(!std::same_as<T, char> && !std::same_as<T, wchar_t>)
    consteval Value(T v) : Value(static_cast<std::uint64_t>(v))
    {
        // Only ever evaluated at compile time, where reaching the throw makes
        // the call ill-formed.
        if (v < 0)
            throw std::out_of_range("negative CTID value");
    }
};

static_assert(sizeof(Value) == sizeof(CTID));

/**
 * The bits of a CTID that hold the marker.
 */
inline constexpr std::uint64_t kMarkerMask{0xF000'0000'0000'0000};

/**
 * The value of those bits in every CTID.
 */
inline constexpr std::uint64_t kMarker{0xC000'0000'0000'0000};

/**
 * The largest ledger sequence that fits beside the marker.
 */
inline constexpr std::uint32_t kMaxLedgerSeq{~kMarkerMask >> 32};

static_assert((kMarker & kMarkerMask) == kMarker);
static_assert(std::has_single_bit(std::uint64_t{kMaxLedgerSeq} + 1));

/**
 * Encodes a CTID.
 *
 * @param ledgerSeq The ledger sequence; at most kMaxLedgerSeq.
 * @param txnIndex The index of the transaction in the ledger; at most 0xFFFF.
 * @param networkID The network ID; at most 0xFFFF.
 * @return The CTID as 16 uppercase hexadecimal digits, or std::nullopt if
 *          a value does not fit in the bits the format has for it.
 */
[[nodiscard]] inline std::optional<std::string>
encodeCTID(std::uint32_t ledgerSeq, std::uint32_t txnIndex, std::uint32_t networkID)
{
    if (ledgerSeq > kMaxLedgerSeq || !std::in_range<std::uint16_t>(txnIndex) ||
        !std::in_range<std::uint16_t>(networkID))
        return std::nullopt;

    auto const value = kMarker | (std::uint64_t{ledgerSeq} << 32) |
        (std::uint64_t{txnIndex} << 16) | std::uint64_t{networkID};

    // The marker occupies the top four bits and is never zero, so the value
    // always has 16 hex digits by construction and needs no padding.
    return std::format("{:X}", value);
}

/**
 * Encodes a CTID from its parts.
 *
 * @param ctid The ledger sequence, transaction index and network ID.
 * @return The CTID as 16 uppercase hexadecimal digits, or std::nullopt if
 *          the ledger sequence is larger than kMaxLedgerSeq.
 */
[[nodiscard]] inline std::optional<std::string>
encodeCTID(CTID ctid)
{
    return encodeCTID(ctid.ledgerSeq, ctid.txnIndex, ctid.networkID);
}

/**
 * Decodes a CTID given as a number.
 *
 * @param ctid The CTID; see Value for the arguments that are accepted.
 * @return The parts of the CTID, or std::nullopt if the value does not
 *          carry the marker.
 */
[[nodiscard]] constexpr std::optional<CTID>
decodeCTID(Value ctid) noexcept
{
    if ((ctid.value & kMarkerMask) != kMarker)
        return std::nullopt;

    return CTID{
        .ledgerSeq = static_cast<std::uint32_t>((ctid.value & ~kMarkerMask) >> 32),
        .txnIndex = static_cast<std::uint16_t>(ctid.value >> 16),
        .networkID = static_cast<std::uint16_t>(ctid.value),
    };
}

/**
 * Decodes a CTID given as text.
 *
 * @param ctid The CTID: exactly 16 hexadecimal digits, in either case.
 * @return The parts of the CTID, or std::nullopt if the text is not one.
 */
[[nodiscard]] inline std::optional<CTID>
decodeCTID(std::string_view ctid) noexcept
{
    if (ctid.size() != 16)
        return std::nullopt;

    std::uint64_t value = 0;

    auto const* const first = ctid.data();
    auto const* const last = first + ctid.size();
    auto const [ptr, ec] = std::from_chars(first, last, value, 16);

    // Reject text that is not made up of hexadecimal digits only.
    if (ec != std::errc{} || ptr != last)
        return std::nullopt;

    return decodeCTID(value);
}

std::optional<CTID> decodeCTID(std::nullptr_t) = delete;

}  // namespace ctid

// Import the public names into the xrpl::rpc namespace. Value stays in ctid:
// callers never need to name it.
using ctid::decodeCTID;
using ctid::encodeCTID;

}  // namespace xrpl::rpc
