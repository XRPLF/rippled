#include <xrpl/tx/invariants/PermissionedDEXInvariant.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>

#include <algorithm>

namespace xrpl {

namespace {

// True when every entry left on the directory page was there before the change: the page only lost
// entries or was only relinked.
bool
dirOnlyLostEntries(SLE::ConstRef before, SLE::ConstRef after)
{
    if (!before || !after)
        return false;

    XRPL_ASSERT(
        before->getType() == ltDIR_NODE && after->getType() == ltDIR_NODE,
        "xrpl::dirOnlyLostEntries : directory nodes");

    auto const& entriesBefore = before->getFieldV256(sfIndexes);
    return std::ranges::all_of(after->getFieldV256(sfIndexes), [&](UInt256 const& key) {
        return std::ranges::find(entriesBefore, key) != entriesBefore.end();
    });
}

}  // namespace

void
ValidPermissionedDEX::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    // Post-fixCleanup3_4_0: skip when after is null (defensive).
    // Pre-amendment: original after-only path via the `if (after && ...)` checks below.
    if (isFeatureEnabled(fixCleanup3_4_0) && !after)
        return;

    auto const trackDomain = [this, isDelete](UInt256 const& domain) {
        domainsOld_.insert(domain);
        if (!isDelete)
            domains_.insert(domain);
    };

    if (after && after->getType() == ltDIR_NODE)
    {
        if (after->isFieldPresent(sfDomainID))
        {
            auto const domain = after->getFieldH256(sfDomainID);
            bool const fix360Enabled = isFeatureEnabled(fixCleanup3_6_0);

            // A book directory page that only lost entries, or was only relinked, records an offer
            // leaving that domain's book, such as the account's own offer cancelled by this tx.
            // Pre-fixCleanup3_6_0: such a page counts as an active domain unless it was erased.
            // Post-fixCleanup3_6_0: it counts only toward the pre-fixCleanup3_4_0 set.
            if (fix360Enabled)
            {
                if (dirOnlyLostEntries(before, after))
                {
                    domainsOld_.insert(domain);
                }
                else
                {
                    trackDomain(domain);
                }
            }
            else
            {
                trackDomain(domain);
            }
        }
    }

    if (after && after->getType() == ltOFFER)
    {
        if (after->isFieldPresent(sfDomainID))
        {
            trackDomain(after->getFieldH256(sfDomainID));
        }
        else
        {
            regularOffersOld_ = true;
            if (!isDelete)
                regularOffers_ = true;
        }

        // pre-fixCleanup3_1_3: hybrid offer missing domain, missing
        // sfAdditionalBooks, or sfAdditionalBooks has more than one entry
        if (after->isFlag(lsfHybrid) &&
            (!after->isFieldPresent(sfDomainID) || !after->isFieldPresent(sfAdditionalBooks) ||
             after->getFieldArray(sfAdditionalBooks).size() > 1))
            badHybridsOld_ = true;

        // post-fixCleanup3_1_3: same as above but also catches size == 0
        if (after->isFlag(lsfHybrid) &&
            (!after->isFieldPresent(sfDomainID) || !after->isFieldPresent(sfAdditionalBooks) ||
             after->getFieldArray(sfAdditionalBooks).size() != 1))
            badHybrids_ = true;
    }
}

bool
ValidPermissionedDEX::finalize(
    STTx const& tx,
    TER const result,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j)
{
    auto const txType = tx.getTxnType();
    if ((txType != ttPAYMENT && txType != ttOFFER_CREATE) || !isTesSuccess(result))
        return true;

    // For each OfferCreate transaction, check if
    // permissioned offers are valid
    bool const isMalformed = view.rules().enabled(fixCleanup3_1_3) ? badHybrids_ : badHybridsOld_;
    if (txType == ttOFFER_CREATE && isMalformed)
    {
        JLOG(j.fatal()) << "Invariant failed: hybrid offer is malformed";
        return false;
    }

    if (!tx.isFieldPresent(sfDomainID))
        return true;

    auto const domain = tx.getFieldH256(sfDomainID);

    if (!view.exists(keylet::permissionedDomain(domain)))
    {
        JLOG(j.fatal()) << "Invariant failed: domain doesn't exist";
        return false;
    }

    // for both payment and OfferCreate, there shouldn't be another domain
    // that's different from the domain specified
    auto const& domains = view.rules().enabled(fixCleanup3_4_0) ? domains_ : domainsOld_;
    for (auto const& d : domains)
    {
        if (d != domain)
        {
            JLOG(j.fatal()) << "Invariant failed: transaction"
                               " consumed wrong domains";
            return false;
        }
    }

    bool const hasRegularOffers =
        view.rules().enabled(fixCleanup3_2_0) ? regularOffers_ : regularOffersOld_;
    if (hasRegularOffers)
    {
        JLOG(j.fatal()) << "Invariant failed: domain transaction"
                           " affected regular offers";
        return false;
    }

    return true;
}

}  // namespace xrpl
