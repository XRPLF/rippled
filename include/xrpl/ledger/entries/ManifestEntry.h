#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PublicKey.h>

namespace xrpl {

/**
 * A validator manifest stored in the ledger by SetManifest.
 *
 * A manifest is stored twice: once under its master key and once under its
 * current ephemeral key, and the two copies name each other with
 * sfManifestID. A revocation names no ephemeral key, so it is stored once,
 * under the master key, with no sfManifestID.
 */
template <typename ViewT>
class ManifestEntry : public SLEBase<ViewT, ltMANIFEST>
{
public:
    using Base = SLEBase<ViewT, ltMANIFEST>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    /**
     * Resolve the copy stored under a key.
     *
     * @param pk The master key or the current ephemeral key of the manifest.
     * @param view The view to read from.
     * @param j The journal.
     */
    explicit ManifestEntry(
        PublicKey const& pk,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::manifest(pk), view, j)
    {
    }
};

using ManifestEntryR = ManifestEntry<ReadView>;
using ManifestEntryW = ManifestEntry<ApplyView>;

}  // namespace xrpl
