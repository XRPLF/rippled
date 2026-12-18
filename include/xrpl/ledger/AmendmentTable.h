#pragma once

#include <xrpl/basics/Log.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/nodestore/Database.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/shamap/SHAMap.h>
#include <xrpl/shamap/SHAMapItem.h>
#include <xrpl/shamap/SHAMapTreeNode.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace xrpl {

class ServiceRegistry;

/**
 * The amendment table stores the list of enabled and potential amendments.
 * Individuals amendments are voted on by validators during the consensus
 * process.
 */
class AmendmentTable
{
public:
    struct FeatureInfo
    {
        FeatureInfo() = delete;
        FeatureInfo(std::string n, UInt256 const& f, VoteBehavior v)
            : name(std::move(n)), feature(f), vote(v)
        {
        }

        std::string const name;
        UInt256 const feature;
        VoteBehavior const vote;
    };

    virtual ~AmendmentTable() = default;

    [[nodiscard]] virtual UInt256
    find(std::string const& name) const = 0;

    virtual bool
    veto(UInt256 const& amendment) = 0;
    virtual bool
    unVeto(UInt256 const& amendment) = 0;

    virtual bool
    enable(UInt256 const& amendment) = 0;

    [[nodiscard]] virtual bool
    isEnabled(UInt256 const& amendment) const = 0;
    [[nodiscard]] virtual bool
    isSupported(UInt256 const& amendment) const = 0;

    /**
     * @brief returns true if one or more amendments on the network
     * have been enabled that this server does not support
     *
     * @return true if an unsupported feature is enabled on the network
     */
    [[nodiscard]] virtual bool
    hasUnsupportedEnabled() const = 0;

    [[nodiscard]] virtual std::optional<NetClock::TimePoint>
    firstUnsupportedExpected() const = 0;

    /** Return the configured majority maturation period required before an
        amendment can be enabled.
    */
    [[nodiscard]] virtual std::chrono::seconds
    getMajorityTime() const = 0;

    [[nodiscard]] virtual json::Value
    getJson(bool isAdmin) const = 0;

    /**
     * Returns a json::ValueType::Object.
     */
    [[nodiscard]] virtual json::Value
    getJson(UInt256 const& amendment, bool isAdmin) const = 0;

    /**
     * Called when a new fully-validated ledger is accepted.
     */
    void
    doValidatedLedger(std::shared_ptr<ReadView const> const& lastValidatedLedger)
    {
        if (needValidatedLedger(lastValidatedLedger->seq()))
        {
            doValidatedLedger(
                lastValidatedLedger->seq(),
                getEnabledAmendments(*lastValidatedLedger),
                getMajorityAmendments(*lastValidatedLedger));
        }
    }

    /**
     * Called to determine whether the amendment logic needs to process
     * a new validated ledger. (If it could have changed things.)
     */
    [[nodiscard]] virtual bool
    needValidatedLedger(LedgerIndex seq) const = 0;

    virtual void
    doValidatedLedger(
        LedgerIndex ledgerSeq,
        std::set<UInt256> const& enabled,
        MajorityAmendmentsT const& majority) = 0;

    // Called when the set of trusted validators changes.
    virtual void
    trustChanged(HashSet<NodeID> const& allTrusted) = 0;

    // Called by the consensus code when we need to
    // inject pseudo-transactions
    virtual std::map<UInt256, std::uint32_t>
    doVoting(
        Rules const& rules,
        NetClock::TimePoint closeTime,
        std::set<UInt256> const& enabledAmendments,
        MajorityAmendmentsT const& majorityAmendments,
        std::vector<std::shared_ptr<STValidation>> const& valSet) = 0;

    // Called by the consensus code when we need to
    // add feature entries to a validation
    [[nodiscard]] virtual std::vector<UInt256>
    doValidation(std::set<UInt256> const& enabled) const = 0;

    // The set of amendments to enable in the genesis ledger
    // This will return all known, non-vetoed amendments.
    // If we ever have two amendments that should not both be
    // enabled at the same time, we should ensure one is vetoed.
    [[nodiscard]] virtual std::vector<UInt256>
    getDesired() const = 0;

    // The function below adapts the API callers expect to the
    // internal amendment table API. This allows the amendment
    // table implementation to be independent of the ledger
    // implementation. These APIs will merge when the view code
    // supports a full ledger API

    void
    doVoting(
        std::shared_ptr<ReadView const> const& lastClosedLedger,
        std::vector<std::shared_ptr<STValidation>> const& parentValidations,
        std::shared_ptr<SHAMap> const& initialPosition,
        beast::Journal j)
    {
        // Ask implementation what to do
        auto const actions = doVoting(
            lastClosedLedger->rules(),
            lastClosedLedger->parentCloseTime(),
            getEnabledAmendments(*lastClosedLedger),
            getMajorityAmendments(*lastClosedLedger),
            parentValidations);

        // Inject appropriate pseudo-transactions
        for (auto const& it : actions)
        {
            STTx const amendTx(ttAMENDMENT, [&it, seq = lastClosedLedger->seq() + 1](auto& obj) {
                obj.setAccountID(sfAccount, AccountID());
                obj.setFieldH256(sfAmendment, it.first);
                obj.setFieldU32(sfLedgerSequence, seq);

                if (it.second != 0)
                    obj.setFieldU32(sfFlags, it.second);
            });

            Serializer s;
            amendTx.add(s);

            JLOG(j.debug()) << "Amendments: Adding pseudo-transaction: "
                            << amendTx.getTransactionID() << ": " << strHex(s.slice()) << ": "
                            << amendTx;

            initialPosition->addGiveItem(
                SHAMapNodeType::TnTransactionNm,
                makeShamapitem(amendTx.getTransactionID(), s.slice()));
        }
    }
};

std::unique_ptr<AmendmentTable>
makeAmendmentTable(
    ServiceRegistry& registry,
    std::chrono::seconds majorityTime,
    std::vector<AmendmentTable::FeatureInfo> const& supported,
    Section const& enabled,
    Section const& vetoed,
    beast::Journal journal);

}  // namespace xrpl
