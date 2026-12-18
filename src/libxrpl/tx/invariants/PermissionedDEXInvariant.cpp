#include <xrpl/tx/invariants/PermissionedDEXInvariant.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>

namespace xrpl {

namespace {

// STAmount equality ignores the issuer of an IOU, so compare the asset too.
bool
isSameAmount(STAmount const& lhs, STAmount const& rhs)
{
    return lhs.asset() == rhs.asset() && lhs == rhs;
}

// A hybrid offer removed from its domain book: it is a regular offer on the
// open book page it was linked to, with the same amounts.
bool
isRemovedFromDomainBook(SLE::ConstRef before, STLedgerEntry const& after)
{
    if (!before || before->getType() != ltOFFER || !before->isFlag(lsfHybrid) ||
        !before->isFieldPresent(sfDomainID) || !before->isFieldPresent(sfAdditionalBooks))
        return false;

    auto const& openBooks = before->getFieldArray(sfAdditionalBooks);
    return openBooks.size() == 1 && !after.isFlag(lsfHybrid) && !after.isFieldPresent(sfDomainID) &&
        !after.isFieldPresent(sfAdditionalBooks) &&
        after.getFieldH256(sfBookDirectory) == openBooks[0].getFieldH256(sfBookDirectory) &&
        after.getFieldU64(sfBookNode) == openBooks[0].getFieldU64(sfBookNode) &&
        isSameAmount(after.getFieldAmount(sfTakerPays), before->getFieldAmount(sfTakerPays)) &&
        isSameAmount(after.getFieldAmount(sfTakerGets), before->getFieldAmount(sfTakerGets));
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
            trackDomain(after->getFieldH256(sfDomainID));
    }

    if (after && after->getType() == ltOFFER)
    {
        // A domain book walk can remove a hybrid offer from the domain book
        // when its owner left the domain.
        // Pre-fixCleanup3_6_0: the walk deletes the offer instead.
        // Post-fixCleanup3_6_0: the remaining regular offer counts toward its
        // former domain.
        bool const removedFromDomainBook = isFeatureEnabled(fixCleanup3_6_0) && !isDelete &&
            isRemovedFromDomainBook(before, *after);

        if (after->isFieldPresent(sfDomainID))
        {
            trackDomain(after->getFieldH256(sfDomainID));
        }
        else if (removedFromDomainBook)
        {
            trackDomain(before->getFieldH256(sfDomainID));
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
