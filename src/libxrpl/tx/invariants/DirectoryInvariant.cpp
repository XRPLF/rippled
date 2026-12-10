#include <xrpl/tx/invariants/DirectoryInvariant.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Book.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

#include <algorithm>
#include <memory>
#include <optional>

namespace xrpl {

namespace {

[[nodiscard]] bool
isRootBookDirectory(SLE const& dir)
{
    // Child page keys do not encode book quality.
    return dir.isFieldPresent(sfExchangeRate) || dir.isFieldPresent(sfTakerPaysCurrency) ||
        dir.isFieldPresent(sfTakerPaysIssuer) || dir.isFieldPresent(sfTakerPaysMPT) ||
        dir.isFieldPresent(sfTakerGetsCurrency) || dir.isFieldPresent(sfTakerGetsIssuer) ||
        dir.isFieldPresent(sfTakerGetsMPT) || dir.isFieldPresent(sfDomainID);
}

[[nodiscard]] bool
badExchangeRate(SLE const& dir)
{
    return isRootBookDirectory(dir) &&
        (!dir.isFieldPresent(sfExchangeRate) ||
         dir.getFieldU64(sfExchangeRate) != getQuality(dir.key()));
}

// A book side is described either by a currency and an issuer or by an MPT,
// never by both and never partially.
[[nodiscard]] std::optional<Asset>
readBookAsset(
    SLE const& dir,
    SF_UINT160 const& currencyField,
    SF_UINT160 const& issuerField,
    SF_UINT192 const& mptField)
{
    auto const currency = dir[~currencyField];
    auto const issuer = dir[~issuerField];
    auto const mpt = dir[~mptField];

    if (currency && issuer && !mpt)
    {
        Issue issue;
        issue.currency = *currency;
        issue.account = *issuer;
        return issue;
    }
    if (!currency && !issuer && mpt)
        return MPTIssue{*mpt};
    return std::nullopt;
}

// The upper 192 bits of a root's key hash the book it serves, so the
// descriptive fields must rebuild them. The low 64 bits hold the quality,
// which badExchangeRate checks.
[[nodiscard]] bool
badBookBase(SLE const& dir)
{
    if (!isRootBookDirectory(dir))
        return false;

    auto const in = readBookAsset(dir, sfTakerPaysCurrency, sfTakerPaysIssuer, sfTakerPaysMPT);
    auto const out = readBookAsset(dir, sfTakerGetsCurrency, sfTakerGetsIssuer, sfTakerGetsMPT);
    if (!in || !out)
        return true;

    Book const book{*in, *out, dir[~sfDomainID]};
    if (!isConsistent(book))
        return true;

    return getBookBase(book) != keylet::quality(Keylet(ltDIR_NODE, dir.key()), 0).key;
}

}  // namespace

void
ValidBookDirectory::visitEntry(
    bool isDelete,
    std::shared_ptr<SLE const> const& before,
    std::shared_ptr<SLE const> const& after)
{
    // New root directories must have exchange-rate and book metadata that
    // match their key. New child directories, and modified directories that
    // change sfRootIndex, must point to an existing root.

    // Only validate newly-created directories and sfRootIndex changes;
    // LedgerStateFix handles legacy bad exchange-rate metadata. Skip deletions
    // because `after` is not guaranteed to be null.
    if (isDelete || !after || after->getType() != ltDIR_NODE)
        return;

    auto const rootIndex = after->getFieldH256(sfRootIndex);
    // Ignore ordinary modifications that do not change which root this
    // directory belongs to. That tolerates legacy bad exchange-rate metadata
    // during normal operation while still checking sfRootIndex changes.
    if (before && before->getFieldH256(sfRootIndex) == rootIndex)
        return;

    if (after->key() == rootIndex)
    {
        badBookDirectory_ = badBookDirectory_ || badExchangeRate(*after);
        badBookBase_ = badBookBase_ || badBookBase(*after);
        return;
    }

    rootIndexes_.insert(rootIndex);
}

bool
ValidBookDirectory::finalize(
    STTx const&,
    TER const,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j)
{
    bool const fix320Enabled = view.rules().enabled(fixCleanup3_2_0);
    bool const fix360Enabled = view.rules().enabled(fixCleanup3_6_0);

    if (fix320Enabled && badBookDirectory_)
    {
        JLOG(j.fatal()) << "Invariant failed: book directory exchange rate "
                           "does not match directory quality";
        return false;
    }

    // A new root must describe the same book its key encodes.
    // Pre-fixCleanup3_6_0: the assets and the domain are not checked.
    // Post-fixCleanup3_6_0: they must rebuild the upper 192 bits of the key,
    // whether or not fixCleanup3_2_0 is enabled.
    if (fix360Enabled && badBookBase_)
    {
        JLOG(j.fatal()) << "Invariant failed: book directory metadata "
                           "does not match directory key";
        return false;
    }

    if (!fix320Enabled)
        return true;

    return std::ranges::all_of(rootIndexes_, [&](auto const& rootIndex) {
        auto const root = view.read(Keylet(ltDIR_NODE, rootIndex));
        if (!root)
        {
            JLOG(j.fatal()) << "Invariant failed: book directory root missing";
            return false;
        }
        return true;
    });
}

}  // namespace xrpl
