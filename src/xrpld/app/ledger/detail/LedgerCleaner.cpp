#include <xrpld/app/ledger/LedgerCleaner.h>

#include <xrpld/app/ledger/InboundLedger.h>
#include <xrpld/app/ledger/InboundLedgers.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/LedgerPersistence.h>
#include <xrpld/app/main/Application.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/core/CurrentThreadName.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/PropertyStream.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/RippleLedgerHash.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/LoadFeeTrack.h>
#include <xrpl/shamap/SHAMapMissingNode.h>

#include <chrono>
#include <condition_variable>
#include <exception>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace xrpl {

/*

LedgerCleaner

Cleans up the ledger. Specifically, resolves these issues:

1. Older versions could leave the SQLite account and transaction databases in
   an inconsistent state. The cleaner identifies these inconsistencies and
   resolves them.

2. Upon request, checks for missing nodes in a ledger and triggers a fetch.

*/

class LedgerCleanerImp : public LedgerCleaner
{
    Application& app_;
    beast::Journal const j_;
    mutable std::mutex mutex_;

    mutable std::condition_variable wakeup_;

    std::thread thread_;

    bool shouldExit_ = false;

    // The lowest ledger in the range we're checking.
    LedgerIndex minRange_ = 0;

    // The highest ledger in the range we're checking
    LedgerIndex maxRange_ = 0;

    // Check all state/transaction nodes
    bool checkNodes_ = false;

    // Rewrite SQL databases
    bool fixTxns_ = false;

    // Number of errors encountered since last success
    int failures_ = 0;

    //--------------------------------------------------------------------------
public:
    LedgerCleanerImp(Application& app, beast::Journal journal) : app_(app), j_(journal)
    {
    }

    ~LedgerCleanerImp() override
    {
        if (thread_.joinable())
            logicError("LedgerCleanerImp::stop not called.");
    }

    void
    start() override
    {
        thread_ = std::thread{&LedgerCleanerImp::run, this};
    }

    void
    stop() override
    {
        JLOG(j_.info()) << "Stopping";
        {
            std::scoped_lock const lock(mutex_);
            shouldExit_ = true;
            wakeup_.notify_one();
        }
        thread_.join();
    }

    //--------------------------------------------------------------------------
    //
    // PropertyStream
    //
    //--------------------------------------------------------------------------

    void
    onWrite(beast::PropertyStream::Map& map) override
    {
        std::scoped_lock const lock(mutex_);

        if (maxRange_ == 0)
        {
            map["status"] = "idle";
        }
        else
        {
            map["status"] = "running";
            map["min_ledger"] = minRange_;
            map["max_ledger"] = maxRange_;
            map["check_nodes"] = checkNodes_ ? "true" : "false";
            map["fix_txns"] = fixTxns_ ? "true" : "false";
            if (failures_ > 0)
                map["fail_counts"] = failures_;
        }
    }

    //--------------------------------------------------------------------------
    //
    // LedgerCleaner
    //
    //--------------------------------------------------------------------------

    void
    clean(json::Value const& params) override
    {
        LedgerIndex minRange = 0;
        LedgerIndex maxRange = 0;
        app_.getLedgerMaster().getFullValidatedRange(minRange, maxRange);

        {
            std::scoped_lock const lock(mutex_);

            maxRange_ = maxRange;
            minRange_ = minRange;
            checkNodes_ = false;
            fixTxns_ = false;
            failures_ = 0;

            /*
            JSON Parameters:

                All parameters are optional. By default the cleaner cleans
                things it thinks are necessary. This behavior can be modified
                using the following options supplied via JSON RPC:

                "ledger"
                    A single unsigned integer representing an individual
                    ledger to clean.

                "min_ledger", "max_ledger"
                    Unsigned integers representing the starting and ending
                    ledger numbers to clean. If unspecified, clean all ledgers.

                "full"
                    A boolean. When true, means clean everything possible.

                "fix_txns"
                    A boolean value indicating whether or not to fix the
                    transactions in the database as well.

                "check_nodes"
                    A boolean, when set to true means check the nodes.

                "stop"
                    A boolean, when true informs the cleaner to gracefully
                    stop its current activities if any cleaning is taking place.
            */

            // Quick way to fix a single ledger
            if (params.isMember(jss::ledger))
            {
                maxRange_ = params[jss::ledger].asUInt();
                minRange_ = params[jss::ledger].asUInt();
                fixTxns_ = true;
                checkNodes_ = true;
            }

            if (params.isMember(jss::max_ledger))
                maxRange_ = params[jss::max_ledger].asUInt();

            if (params.isMember(jss::min_ledger))
                minRange_ = params[jss::min_ledger].asUInt();

            if (params.isMember(jss::full))
                fixTxns_ = checkNodes_ = params[jss::full].asBool();

            if (params.isMember(jss::fix_txns))
                fixTxns_ = params[jss::fix_txns].asBool();

            if (params.isMember(jss::check_nodes))
                checkNodes_ = params[jss::check_nodes].asBool();

            if (params.isMember(jss::stop) && params[jss::stop].asBool())
                minRange_ = maxRange_ = 0;

            // A range wakes the thread. The thread clears the range only under this mutex, when it
            // ends a pass, so a request made at any other time is never lost.
            wakeup_.notify_one();
        }
    }

    //--------------------------------------------------------------------------
    //
    // LedgerCleanerImp
    //
    //--------------------------------------------------------------------------
private:
    /**
     * @brief Run the body of the cleaner thread.
     *
     * Parks until a range is set (by clean()) or stop() is called, then runs one cleaning pass.
     * The range is the only record of a request. A pass clears it under the mutex when it ends,
     * and the thread tests it under the same mutex before it parks, so a request that arrives
     * between two passes is not lost. A pass that throws is logged and abandoned, and the thread
     * parks again, so no exception leaves this thread.
     */
    void
    run()
    {
        beast::setCurrentThreadName("LedgerCleaner");
        JLOG(j_.debug()) << "Started";

        while (true)
        {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wakeup_.wait(lock, [this] { return shouldExit_ || maxRange_ != 0; });
                if (shouldExit_)
                    break;
            }

            // The thread's only exception boundary. The loop above then parks the thread.
            auto const abandon = [this](std::string const& reason) {
                JLOG(j_.error()) << "Ledger cleaner pass stopped by " << reason;

                // Nothing is running anymore, so the status must not report a range.
                std::scoped_lock const lock(mutex_);
                minRange_ = maxRange_ = 0;
            };
            try
            {
                doLedgerCleaner();
            }
            catch (std::exception const& e)
            {
                abandon(std::format("exception: {}", e.what()));
            }
            catch (...)
            {
                // An exception that is not a std::exception has no message, but it must not leave
                // the thread either.
                abandon("an unknown exception");
            }
        }
    }

    // VFALCO TODO This should return std::optional<UInt256>
    LedgerHash
    getLedgerHash(std::shared_ptr<ReadView const>& ledger, LedgerIndex index)
    {
        std::optional<LedgerHash> hash;
        try
        {
            hash = hashOfSeq(*ledger, index, j_);
        }
        catch (SHAMapMissingNode const& mn)
        {
            JLOG(j_.warn()) << "Ledger #" << ledger->header().seq << ": " << mn.what();
            app_.getInboundLedgers().acquire(
                ledger->header().hash, ledger->header().seq, InboundLedger::Reason::GENERIC);
        }
        return hash ? *hash : beast::kZero;  // kludge
    }

    /**
     * Process a single ledger
     * @param ledgerIndex The index of the ledger to process.
     * @param ledgerHash  The known correct hash of the ledger.
     * @param doNodes Ensure all ledger nodes are in the node db.
     * @param doTxns Reprocess (account) transactions to SQL databases.
     * @return `true` if the ledger was cleaned.
     */
    bool
    doLedger(
        LedgerIndex const& ledgerIndex,
        LedgerHash const& ledgerHash,
        bool doNodes,
        bool doTxns)
    {
        auto const nodeLedger = app_.getInboundLedgers().acquire(
            ledgerHash, ledgerIndex, InboundLedger::Reason::GENERIC);
        if (!nodeLedger)
        {
            JLOG(j_.debug()) << "Ledger " << ledgerIndex << " not available";
            app_.getLedgerMaster().clearLedger(ledgerIndex);
            app_.getInboundLedgers().acquire(
                ledgerHash, ledgerIndex, InboundLedger::Reason::GENERIC);
            return false;
        }

        Rules const rules{app_.config().features};
        Fees const fees = app_.config().fees.toFees();
        auto const dbLedger = loadByIndex(ledgerIndex, rules, fees, app_);
        if (!dbLedger || (dbLedger->header().hash != ledgerHash) ||
            (dbLedger->header().parentHash != nodeLedger->header().parentHash))
        {
            // Ideally we'd also check for more than one ledger with that index
            JLOG(j_.debug()) << "Ledger " << ledgerIndex << " mismatches SQL DB";
            doTxns = true;
        }

        if (!app_.getLedgerMaster().fixIndex(ledgerIndex, ledgerHash))
        {
            JLOG(j_.debug()) << "ledger " << ledgerIndex << " had wrong entry in history";
            doTxns = true;
        }

        if (doNodes && !nodeLedger->walkLedger(app_.getJournal("Ledger")))
        {
            JLOG(j_.debug()) << "Ledger " << ledgerIndex << " is missing nodes";
            app_.getLedgerMaster().clearLedger(ledgerIndex);
            app_.getInboundLedgers().acquire(
                ledgerHash, ledgerIndex, InboundLedger::Reason::GENERIC);
            return false;
        }

        if (doTxns && !pendSaveValidated(app_, nodeLedger, true, false))
        {
            JLOG(j_.debug()) << "Failed to save ledger " << ledgerIndex;
            return false;
        }

        return true;
    }

    /**
     * Returns the hash of the specified ledger.
     * @param ledgerIndex The index of the desired ledger.
     * @param referenceLedger [out] An optional known good subsequent ledger.
     * @return The hash of the ledger. This will be all-bits-zero if not found.
     */
    LedgerHash
    getHash(LedgerIndex const& ledgerIndex, std::shared_ptr<ReadView const>& referenceLedger)
    {
        LedgerHash ledgerHash;

        if (!referenceLedger || (referenceLedger->header().seq < ledgerIndex))
        {
            referenceLedger = app_.getLedgerMaster().getValidatedLedger();
            if (!referenceLedger)
            {
                JLOG(j_.warn()) << "No validated ledger";
                return ledgerHash;  // Nothing we can do. No validated ledger.
            }
        }

        if (referenceLedger->header().seq >= ledgerIndex)
        {
            // See if the hash for the ledger we need is in the reference ledger
            ledgerHash = getLedgerHash(referenceLedger, ledgerIndex);
            if (ledgerHash.isZero())
            {
                // No. Try to get another ledger that might have the hash we
                // need: compute the index and hash of a ledger that will have
                // the hash we need.
                LedgerIndex const refIndex = getCandidateLedger(ledgerIndex);
                LedgerHash const refHash = getLedgerHash(referenceLedger, refIndex);

                bool const nonzero(refHash.isNonZero());
                XRPL_ASSERT(nonzero, "xrpl::LedgerCleanerImp::getHash : nonzero hash");
                if (nonzero)
                {
                    // We found the hash and sequence of a better reference
                    // ledger.
                    referenceLedger = app_.getInboundLedgers().acquire(
                        refHash, refIndex, InboundLedger::Reason::GENERIC);
                    if (referenceLedger)
                        ledgerHash = getLedgerHash(referenceLedger, ledgerIndex);
                }
            }
        }
        else
        {
            JLOG(j_.warn()) << "Validated ledger is prior to target ledger";
        }

        return ledgerHash;
    }

    /**
     * Run the ledger cleaner.
     */
    void
    doLedgerCleaner()
    {
        auto const shouldExit = [this] {
            std::scoped_lock const lock(mutex_);
            return shouldExit_;
        };

        std::shared_ptr<ReadView const> goodLedger;

        while (!shouldExit())
        {
            LedgerIndex ledgerIndex = 0;
            LedgerHash ledgerHash;
            bool doNodes = false;
            bool doTxns = false;

            if (app_.getFeeTrack().isLoadedLocal())
            {
                JLOG(j_.debug()) << "Waiting for load to subside";
                std::this_thread::sleep_for(std::chrono::seconds(5));
                continue;
            }

            {
                std::scoped_lock const lock(mutex_);
                if ((minRange_ > maxRange_) || (maxRange_ == 0) || (minRange_ == 0))
                {
                    minRange_ = maxRange_ = 0;
                    return;
                }
                ledgerIndex = maxRange_;
                doNodes = checkNodes_;
                doTxns = fixTxns_;
            }

            ledgerHash = getHash(ledgerIndex, goodLedger);

            bool fail = false;
            if (ledgerHash.isZero())
            {
                JLOG(j_.info()) << "Unable to get hash for ledger " << ledgerIndex;
                fail = true;
            }
            else if (!doLedger(ledgerIndex, ledgerHash, doNodes, doTxns))
            {
                JLOG(j_.info()) << "Failed to process ledger " << ledgerIndex;
                fail = true;
            }

            if (fail)
            {
                {
                    std::scoped_lock const lock(mutex_);
                    ++failures_;
                }
                // Wait for acquiring to catch up to us
                std::this_thread::sleep_for(std::chrono::seconds(2));
            }
            else
            {
                {
                    std::scoped_lock const lock(mutex_);
                    if (ledgerIndex == minRange_)
                        ++minRange_;
                    if (ledgerIndex == maxRange_)
                        --maxRange_;
                    failures_ = 0;
                }
                // Reduce I/O pressure and wait for acquiring to catch up to us
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    }
};

std::unique_ptr<LedgerCleaner>
makeLedgerCleaner(Application& app, beast::Journal journal)
{
    return std::make_unique<LedgerCleanerImp>(app, journal);
}

}  // namespace xrpl
