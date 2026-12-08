#include <xrpld/app/consensus/RCLValidations.h>

#include <xrpld/app/ledger/InboundLedger.h>
#include <xrpld/app/ledger/InboundLedgers.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/OnChainManifests.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/TimeKeeper.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/Overlay.h>
#include <xrpld/overlay/Peer.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/consensus/Validations.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/PerfLog.h>
#include <xrpl/ledger/entries/LedgerHashesEntry.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/RippleLedgerHash.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <tuple>

namespace xrpl {

RCLValidatedLedger::RCLValidatedLedger(MakeGenesis)
    : ledgerID_{0}, ledgerSeq_{0}, j_{beast::Journal::getNullSink()}
{
}

RCLValidatedLedger::RCLValidatedLedger(
    std::shared_ptr<Ledger const> const& ledger,
    beast::Journal j)
    : ledgerID_{ledger->header().hash}, ledgerSeq_{ledger->seq()}, j_{j}
{
    LedgerHashesEntryR const hashIndex(*ledger, j_);
    if (hashIndex)
    {
        XRPL_ASSERT(
            hashIndex->getFieldU32(sfLastLedgerSequence) == (seq() - 1),
            "xrpl::RCLValidatedLedger::RCLValidatedLedger(Ledger) : valid "
            "last ledger sequence");
        ancestors_ = hashIndex->getFieldV256(sfHashes).value();
    }
    else
    {
        JLOG(j_.warn()) << "Ledger " << ledgerSeq_ << ":" << ledgerID_
                        << " missing recent ancestor hashes";
    }
}

auto
RCLValidatedLedger::minSeq() const -> Seq
{
    return seq() - std::min(seq(), static_cast<Seq>(ancestors_.size()));
}

auto
RCLValidatedLedger::seq() const -> Seq
{
    return ledgerSeq_;
}
auto
RCLValidatedLedger::id() const -> ID
{
    return ledgerID_;
}

auto
RCLValidatedLedger::operator[](Seq const& s) const -> ID
{
    if (s >= minSeq() && s <= seq())
    {
        if (s == seq())
            return ledgerID_;
        Seq const diff = seq() - s;
        return ancestors_[ancestors_.size() - diff];
    }

    JLOG(j_.warn()) << "Unable to determine hash of ancestor seq=" << s
                    << " from ledger hash=" << ledgerID_ << " seq=" << ledgerSeq_
                    << " (available: " << minSeq() << "-" << seq() << ")";
    // Default ID that is less than all others
    return ID{0};
}

// Return the sequence number of the earliest possible mismatching ancestor
RCLValidatedLedger::Seq
mismatch(RCLValidatedLedger const& a, RCLValidatedLedger const& b)
{
    using Seq = RCLValidatedLedger::Seq;

    // Find overlapping interval for known sequence for the ledgers
    Seq const lower = std::max(a.minSeq(), b.minSeq());
    Seq const upper = std::min(a.seq(), b.seq());

    Seq curr = upper;
    while (curr != Seq{0} && a[curr] != b[curr] && curr >= lower)
        --curr;

    // If the searchable interval mismatches entirely, then we have to
    // assume the ledgers mismatch starting post genesis ledger
    return (curr < lower) ? Seq{1} : (curr + Seq{1});
}

RCLValidationsAdaptor::RCLValidationsAdaptor(Application& app, beast::Journal j) : app_(app), j_(j)
{
}

NetClock::time_point
RCLValidationsAdaptor::now() const
{
    return app_.getTimeKeeper().closeTime();
}

std::optional<RCLValidatedLedger>
RCLValidationsAdaptor::acquire(LedgerHash const& hash)
{
    using namespace std::chrono_literals;
    auto const ledger = perf::measureDurationAndLog(
        [&] { return app_.getLedgerMaster().getLedgerByHash(hash); }, "getLedgerByHash", 10ms, j_);

    if (!ledger)
    {
        JLOG(j_.debug()) << "Need validated ledger for preferred ledger analysis " << hash;

        Application* pApp = &app_;

        app_.getJobQueue().addJob(JtAdvance, "GetConsL2", [pApp, hash, this] {
            JLOG(j_.debug()) << "JOB advanceLedger getConsensusLedger2 started";
            pApp->getInboundLedgers().acquireAsync(hash, 0, InboundLedger::Reason::CONSENSUS);
        });
        return std::nullopt;
    }

    XRPL_ASSERT(
        !ledger->open() && ledger->isImmutable(),
        "xrpl::RCLValidationsAdaptor::acquire : valid ledger state");
    XRPL_ASSERT(
        ledger->header().hash == hash, "xrpl::RCLValidationsAdaptor::acquire : ledger hash match");

    return RCLValidatedLedger(ledger, j_);
}

std::optional<ValStatus>
handleNewValidation(
    Application& app,
    std::shared_ptr<STValidation> const& val,
    std::string const& source,
    beast::Journal j,
    BypassAccept const bypassAccept)
{
    auto const& signingKey = val->getSignerPublic();
    auto const& hash = val->getLedgerHash();
    auto const seq = val->getFieldU32(sfLedgerSequence);

    // A validator that rotated its ephemeral key while this node was not
    // listening signs with a key no held manifest mentions, which is
    // indistinguishable from a validator this node has never heard of. Every
    // manifest published on-chain is written at its ephemeral keylet as well
    // as its master one, so that binding is recoverable in a single read.
    //
    // Done here rather than left to the next consensus round, because
    // ManifestCache::applyLedger() runs there against the master keys already
    // trusted and so cannot resolve a key whose master is what is missing.
    // Resolving now also means this validation is classified in the round it
    // arrived in rather than written off along with every other one until the
    // trusted set is next recomputed.
    //
    // The read is of the last validated ledger, which the peers of this node
    // agree on, and not of the open ledger.
    if (app.getValidatorManifests().getMasterKey(signingKey) == signingKey)
    {
        std::ignore =
            applyLedgerSigningKey(app.getValidatorManifests(), app.getLedgerMaster(), signingKey);

        // The cache applies the ledger's manifest as `Capped`, because the
        // master key is not known before the read. That puts a master key
        // that the cache did not hold in an untrusted tier, from which the
        // cache can evict it. A listed key has no tier.
        if (app.getValidators().listed(signingKey))
        {
            app.getValidatorManifests().promoteToTrusted(
                app.getValidatorManifests().getMasterKey(signingKey));
        }
    }

    // A validation arrives trusted only when this node signed it; a manifest
    // applied during the round can revoke or replace that signing key.
    auto masterKey = app.getValidators().getTrustedKey(signingKey);

    if (!val->isTrusted() && masterKey)
    {
        val->setTrusted();
    }
    else if (val->isTrusted() && !masterKey)
    {
        val->setUntrusted();
        JLOG(j.warn()) << "This node's validation is signed with "
                       << toBase58(TokenType::NodePublic, signingKey)
                       << ", a key no longer trusted";
    }

    // If not currently trusted, see if signer is currently listed
    if (!masterKey)
        masterKey = app.getValidators().getListedKey(signingKey);

    // masterKey is set only if the validator is trusted or listed. For an
    // unlisted signer with a verified signature, record liveness in the
    // manifest cache. If this promotes the key's manifest out of probation or
    // releases a throttled update, relay it once so peers learn the key.
    if (!masterKey)
    {
        if (auto const serialized = app.getValidatorManifests().noteKeyUse(signingKey))
        {
            protocol::TMManifests tm;
            tm.add_list()->set_stobject(*serialized);
            app.getOverlay().foreach([m = std::make_shared<Message>(tm, protocol::mtMANIFESTS)](
                                         std::shared_ptr<Peer> const& p) { p->send(m); });
        }
        return std::nullopt;
    }

    auto& validations = app.getValidations();

    // A manifest applied since deserialization can change the NodeID
    auto const nodeID = calcNodeID(*masterKey);
    val->setNodeID(nodeID);
    auto const outcome = validations.add(nodeID, val);

    if (outcome == ValStatus::Current)
    {
        if (val->isTrusted())
        {
            if (bypassAccept == BypassAccept::Yes)
            {
                JLOG(j.trace()) << "Bypassing checkAccept for validation " << val->getLedgerHash();
            }
            else
            {
                app.getLedgerMaster().checkAccept(hash, seq);
            }
        }
        return outcome;
    }

    // Log conflicting and multiple validations, at error level when the
    // validator is trusted and at info level otherwise.
    //
    // NetworkOPsImp::recvValidation asks for them to be relayed, so that
    // peers observe them too and can alert the validators' operators: always
    // when the validator is trusted, and otherwise when [relay_validations]
    // is "all" and the signer is listed.
    if (auto const ls = val->isTrusted() ? validations.adaptor().journal().error()
                                         : validations.adaptor().journal().info();
        ls.active())
    {
        auto const id = [&masterKey, &signingKey] {
            auto ret = toBase58(TokenType::NodePublic, signingKey);

            if (masterKey && masterKey != signingKey)
                ret += ":" + toBase58(TokenType::NodePublic, *masterKey);

            return ret;
        }();

        if (outcome == ValStatus::Conflicting)
        {
            ls << "Byzantine Behavior Detector: " << (val->isTrusted() ? "trusted " : "untrusted ")
               << id << ": Conflicting validation for " << seq << "!\n["
               << val->getSerializer().slice() << "]";
        }

        if (outcome == ValStatus::Multiple)
        {
            ls << "Byzantine Behavior Detector: " << (val->isTrusted() ? "trusted " : "untrusted ")
               << id << ": Multiple validations for " << seq << "/" << hash << "!\n["
               << val->getSerializer().slice() << "]";
        }
    }

    return outcome;
}

UInt256
validationUniqueId(Slice const& serialized)
{
    return sha512Half(HashPrefix::Validation, serialized);
}

}  // namespace xrpl
