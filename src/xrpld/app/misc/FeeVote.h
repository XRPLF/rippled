#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Fees.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/shamap/SHAMap.h>

#include <memory>
#include <vector>

namespace xrpl {

/**
 * Manager to process fee votes.
 */
class FeeVote
{
public:
    virtual ~FeeVote() = default;

    /**
     * Add local fee preference to validation.
     *
     * @param lastFees The fees of the ledger being validated.
     * @param rules The rules of the ledger being validated.
     * @param val The validation to add the fee vote to.
     */
    virtual void
    doValidation(Fees const& lastFees, Rules const& rules, STValidation& val) = 0;

    /**
     * Cast our local vote on the fee.
     *
     * @param lastClosedLedger
     * @param initialPosition
     */
    virtual void
    doVoting(
        std::shared_ptr<ReadView const> const& lastClosedLedger,
        std::vector<std::shared_ptr<STValidation>> const& parentValidations,
        std::shared_ptr<SHAMap> const& initialPosition) = 0;
};

struct FeeSetup;
/**
 * Create an instance of the FeeVote logic.
 * @param setup The fee schedule to vote for.
 * @param journal Where to log.
 */
std::unique_ptr<FeeVote>
makeFeeVote(FeeSetup const& setup, beast::Journal journal);

}  // namespace xrpl
