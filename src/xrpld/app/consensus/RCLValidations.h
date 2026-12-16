#pragma once

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/consensus/Validations.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/RippleLedgerHash.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/UintTypes.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl {

class Application;

enum class BypassAccept : bool { No = false, Yes };

/**
 * Wrapper over STValidation for generic Validation code
 *
 * Wraps an STValidation for compatibility with the generic validation code.
 */
class RCLValidation
{
    std::shared_ptr<STValidation> val_;

public:
    using NodeKey = xrpl::PublicKey;
    using NodeID = xrpl::NodeID;

    /**
     * Constructor
     *
     * @param v The validation to wrap.
     */
    RCLValidation(std::shared_ptr<STValidation> v) : val_{std::move(v)}
    {
    }

    /**
     * Validated ledger's hash
     */
    [[nodiscard]] UInt256
    ledgerID() const
    {
        return val_->getLedgerHash();
    }

    /**
     * Validated ledger's sequence number (0 if none)
     */
    [[nodiscard]] std::uint32_t
    seq() const
    {
        return val_->getFieldU32(sfLedgerSequence);
    }

    /**
     * Validation's signing time
     */
    [[nodiscard]] NetClock::time_point
    signTime() const
    {
        return val_->getSignTime();
    }

    /**
     * Validated ledger's first seen time
     */
    [[nodiscard]] NetClock::time_point
    seenTime() const
    {
        return val_->getSeenTime();
    }

    /**
     * Public key of validator that published the validation
     */
    [[nodiscard]] PublicKey
    key() const
    {
        return val_->getSignerPublic();
    }

    /**
     * NodeID of validator that published the validation
     */
    [[nodiscard]] NodeID
    nodeID() const
    {
        return val_->getNodeID();
    }

    /**
     * Whether the validation is considered trusted.
     */
    [[nodiscard]] bool
    trusted() const
    {
        return val_->isTrusted();
    }

    void
    setTrusted()
    {
        val_->setTrusted();
    }

    void
    setUntrusted()
    {
        val_->setUntrusted();
    }

    /**
     * Whether the validation is full (not-partial)
     */
    [[nodiscard]] bool
    full() const
    {
        return val_->isFull();
    }

    /**
     * Get the load fee of the validation if it exists
     */
    [[nodiscard]] std::optional<std::uint32_t>
    loadFee() const
    {
        return ~(*val_)[~sfLoadFee];
    }

    /**
     * Get the cookie specified in the validation (0 if not set)
     */
    [[nodiscard]] std::uint64_t
    cookie() const
    {
        return (*val_)[sfCookie];
    }

    /**
     * Extract the underlying STValidation being wrapped
     */
    [[nodiscard]] std::shared_ptr<STValidation>
    unwrap() const
    {
        return val_;
    }
};

/**
 * Wraps a ledger instance for use in generic Validations LedgerTrie.
 *
 * The LedgerTrie models a ledger's history as a map from Seq -> ID. Any
 * two ledgers that have the same ID for a given Seq have the same ID for
 * all earlier sequences (e.g. shared ancestry). In practice, a ledger only
 * conveniently has the prior 256 ancestor hashes available. For
 * RCLValidatedLedger, we treat any ledgers separated by more than 256 Seq as
 * distinct.
 */
class RCLValidatedLedger
{
public:
    using ID = LedgerHash;
    using Seq = LedgerIndex;
    struct MakeGenesis
    {
        explicit MakeGenesis() = default;
    };

    RCLValidatedLedger(MakeGenesis);

    RCLValidatedLedger(std::shared_ptr<Ledger const> const& ledger, beast::Journal j);

    /**
     * The sequence (index) of the ledger
     */
    [[nodiscard]] Seq
    seq() const;

    /**
     * The ID (hash) of the ledger
     */
    [[nodiscard]] ID
    id() const;

    /**
     * Lookup the ID of the ancestor ledger
     *
     * @param s The sequence (index) of the ancestor
     * @return The ID of this ledger's ancestor with that sequence number or
     *         ID{0} if one was not determined
     */
    ID
    operator[](Seq const& s) const;

    /**
     * Find the sequence number of the earliest mismatching ancestor
     */
    friend Seq
    mismatch(RCLValidatedLedger const& a, RCLValidatedLedger const& b);

    [[nodiscard]] Seq
    minSeq() const;

private:
    ID ledgerID_;
    Seq ledgerSeq_;
    std::vector<UInt256> ancestors_;
    beast::Journal j_;
};

/**
 * Generic validations adaptor class for RCL
 *
 * Manages storing and writing stale RCLValidations to the sqlite DB and
 * acquiring validated ledgers from the network.
 */
class RCLValidationsAdaptor
{
public:
    // Type definitions for generic Validation
    using Mutex = std::mutex;
    using Validation = RCLValidation;
    using Ledger = RCLValidatedLedger;

    RCLValidationsAdaptor(Application& app, beast::Journal j);

    /**
     * Current time used to determine if validations are stale.
     */
    [[nodiscard]] NetClock::time_point
    now() const;

    /**
     * Attempt to acquire the ledger with given id from the network
     */
    std::optional<RCLValidatedLedger>
    acquire(LedgerHash const& id);

    [[nodiscard]] beast::Journal
    journal() const
    {
        return j_;
    }

private:
    Application& app_;
    beast::Journal j_;
};

/**
 * Alias for RCL-specific instantiation of generic Validations
 */
using RCLValidations = Validations<RCLValidationsAdaptor>;

/**
 * Handle a new validation
 *
 * Also sets the trust status of a validation based on the validating node's
 * public key and this node's current UNL, and sets its NodeID to the one it
 * is stored under, from the master key a manifest now maps its signer to. A
 * validation this node signed is marked untrusted when a manifest has since
 * revoked or replaced the signing key it was signed with.
 *
 * A validation whose signer is neither trusted nor listed is not added.
 *
 * @param app Application object containing validations and ledgerMaster
 * @param val The validation to add
 * @param source Where the validation came from. Unused.
 * @param j Journal for the messages this function logs
 * @param bypassAccept Yes to skip `LedgerMaster::checkAccept` for a current
 *        trusted validation
 *
 * @return The outcome of adding the validation to this node's validations,
 *         or unset when its signer is neither trusted nor listed
 */
std::optional<ValStatus>
handleNewValidation(
    Application& app,
    std::shared_ptr<STValidation> const& val,
    std::string const& source,
    beast::Journal j,
    BypassAccept const bypassAccept = BypassAccept::No);

/**
 * Calculate the key that identifies a serialized validation, such as in the
 * HashRouter.
 *
 * The bytes are hashed after HashPrefix::Validation. A peer chooses the bytes
 * it sends, but not the prefix. So it cannot make the key of a validation
 * equal a transaction ID, which is hashed after its own prefix. An unprefixed
 * key, such as a proposal's, can be matched only when the data it hashes
 * starts with this prefix.
 *
 * @param serialized The validation's bytes, as sent between peers
 * @return The validation's key
 */
UInt256
validationUniqueId(Slice const& serialized);

}  // namespace xrpl
