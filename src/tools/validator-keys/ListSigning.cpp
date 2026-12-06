#include <tools/validator-keys/ListSigning.h>

#include <tools/validator-keys/Error.h>
#include <tools/validator-keys/Files.h>
#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/Manifest.h>

#include <boost/algorithm/string.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl::tools {

namespace {

/**
 * The largest value a server reads for sequence, expiration and effective.
 */
constexpr std::int64_t kMaxListInteger = std::numeric_limits<std::int32_t>::max();

/**
 * An integer field as a server reads it: type Int, so at most kMaxListInteger.
 */
[[nodiscard]] std::optional<std::uint32_t>
listInteger(json::Value const& document, char const* name)
{
    if (!document.isMember(name) || !document[name].isInt() || document[name].asInt() < 0)
        return std::nullopt;
    return document[name].asUInt();
}

[[nodiscard]] std::string
integerError(char const* name, std::int64_t least)
{
    return std::format("\"{}\" must be an integer from {} to {}", name, least, kMaxListInteger);
}

/**
 * Field checks over a parsed list; `bytes` are the bytes signed for it.
 */
[[nodiscard]] Expected<UnsignedList>
checkedList(std::string bytes, json::Value const& document)
{
    UnsignedList list;
    list.bytes = std::move(bytes);

    auto const sequence = listInteger(document, jss::sequence);
    if (!sequence || *sequence == 0)
        return runtimeError(integerError(jss::sequence, 1));
    list.sequence = *sequence;

    // A server takes a missing effective time as 0 and needs expiration after it.
    auto const expiration = listInteger(document, jss::expiration);
    if (!expiration || *expiration == 0)
        return runtimeError(integerError(jss::expiration, 1));
    list.expiration = *expiration;

    if (document.isMember(jss::effective))
    {
        auto const effective = listInteger(document, jss::effective);
        if (!effective)
            return runtimeError(integerError(jss::effective, 0));
        if (*effective >= list.expiration)
            return runtimeError(R"("effective" must be earlier than "expiration")");
        list.effective = effective;
    }

    if (!document.isMember(jss::validators) || !document[jss::validators].isArray() ||
        document[jss::validators].size() == 0)
        return runtimeError("\"validators\" must be a non-empty array");

    list.validators.reserve(document[jss::validators].size());
    std::set<PublicKey> seen;
    for (auto const& entry : document[jss::validators])
    {
        if (!entry.isObject() || !entry.isMember(jss::validation_public_key) ||
            !entry[jss::validation_public_key].isString())
            return runtimeError("every validator needs a \"validation_public_key\" string");

        auto const keyText = entry[jss::validation_public_key].asString();
        auto const key = parseHexKey(keyText);
        if (!key)
        {
            return runtimeError(
                std::format("\"validation_public_key\" is not a hex public key: {}", keyText));
        }
        // A server counts each entry toward the key's publisher count
        // (ValidatorList::updatePublisherList), so a repeat would count one
        // publisher twice against the list threshold.
        if (!seen.insert(*key).second)
        {
            return runtimeError(std::format("\"validators\" lists {} more than once", keyText));
        }

        if (entry.isMember(jss::manifest))
        {
            if (!entry[jss::manifest].isString())
            {
                return runtimeError(
                    std::format("\"manifest\" must be a base64 string for {}", keyText));
            }
            auto const manifest = parseManifest(entry[jss::manifest].asString());
            if (!manifest)
            {
                return runtimeError(std::format("\"manifest\" does not verify for {}", keyText));
            }
            if (manifest->masterKey != *key)
            {
                return runtimeError(
                    std::format("\"manifest\" belongs to another key than {}", keyText));
            }
        }

        list.validators.push_back(*key);
    }

    return list;
}

[[nodiscard]] Expected<json::Value>
parseObject(std::string const& text)
{
    auto document = parseJson(text);
    if (!document || !document->isObject())
        return runtimeError("Not a JSON object");
    return std::move(*document);
}

/**
 * The list in a blob's bytes, checked as an unsigned list is.
 */
[[nodiscard]] Expected<UnsignedList>
parsedList(std::string const& bytes)
{
    auto const document = parseObject(bytes);
    if (!document)
        return std::unexpected(document.error());
    return checkedList(bytes, *document);
}

/**
 * A published blob's list, checked as an unsigned list is: the tool copies only
 * a blob it would sign itself.
 */
[[nodiscard]] Expected<UnsignedList>
blobList(std::string const& blobBytes)
{
    auto list = parsedList(blobBytes);
    if (!list)
    {
        return runtimeError(
            std::format("The list to append to holds an invalid blob: {}", list.error().message));
    }
    return list;
}

/**
 * One blob of a published list: a version 1 document's own, or one entry of
 * `blobs_v2`.
 */
struct BlobEntry
{
    std::string blob;
    std::string signature;
    std::optional<std::string> manifest;
};

/**
 * Reads a `blobs_v2` entry as a server does: an object with `blob` and
 * `signature` strings and an optional `manifest` string.
 */
[[nodiscard]] std::optional<BlobEntry>
blobEntry(json::Value const& entry)
{
    if (!entry.isObject() || !entry.isMember(jss::blob) || !entry[jss::blob].isString() ||
        !entry.isMember(jss::signature) || !entry[jss::signature].isString() ||
        (entry.isMember(jss::manifest) && !entry[jss::manifest].isString()))
        return std::nullopt;
    BlobEntry result;
    result.blob = entry[jss::blob].asString();
    result.signature = entry[jss::signature].asString();
    if (entry.isMember(jss::manifest))
        result.manifest = entry[jss::manifest].asString();
    return result;
}

/**
 * `Current` is the token's manifest.
 */
enum class ManifestAge : bool { Older = false, Current = true };

/**
 * The age of a manifest in the document to append to: `Current` when it is
 * the token's. A server that applied a manifest rejects an older or equal one, and with it every
 * blob signed under it, so any other manifest must be older. It must also
 * verify for the same master key, or its blobs were never the publisher's.
 */
[[nodiscard]] Expected<ManifestAge>
manifestAge(std::string_view base64, Manifest const& current)
{
    auto const published = parseManifest(base64);
    if (!published)
        return runtimeError("The list to append to holds an invalid manifest");
    if (published->serialized == current.serialized)
        return ManifestAge::Current;
    if (published->masterKey != current.masterKey)
        return runtimeError("The list to append to holds a manifest for another master key");
    if (!published->signingKey)
        return runtimeError("The list to append to holds an invalid manifest");
    if (published->sequence >= current.sequence)
    {
        return runtimeError(
            std::format(
                "The list to append to was signed under manifest sequence {}; append with a "
                "token whose manifest sequence is higher",
                published->sequence));
    }
    return ManifestAge::Older;
}

/**
 * The blobs of the version 2 document `existing` that a list of `sequence`
 * can be appended to: every blob is signed under `current`, and those that
 * have not expired at `now` are returned.
 */
[[nodiscard]] Expected<json::Value>
blobsToKeep(
    json::Value const& existing,
    Manifest const& current,
    PublicKey const& signingKey,
    std::uint32_t sequence,
    std::uint32_t now)
{
    if (!existing.isObject() || !existing.isMember(jss::version) ||
        !existing[jss::version].isInt() ||
        std::cmp_not_equal(existing[jss::version].asInt(), kListVersion2) ||
        !existing.isMember(jss::blobs_v2) || !existing[jss::blobs_v2].isArray() ||
        !existing.isMember(jss::manifest) || !existing[jss::manifest].isString())
        return runtimeError("The list to append to is not a version 2 list");
    if (!existing.isMember(jss::public_key) || !existing[jss::public_key].isString() ||
        !boost::iequals(existing[jss::public_key].asString(), strHex(current.masterKey)))
        return runtimeError("The list to append to belongs to another master key");

    auto const topManifestAge = manifestAge(existing[jss::manifest].asString(), current);
    if (!topManifestAge)
        return std::unexpected(topManifestAge.error());

    // A server ignores an expired blob and verify_list fails a document
    // holding one, so expired blobs are left out; their sequences still
    // bound the appended list's.
    json::Value kept(json::ValueType::Array);
    std::uint32_t highest = 0;
    for (auto const& json : existing[jss::blobs_v2])
    {
        auto const entry = blobEntry(json);
        if (!entry)
            return runtimeError("The list to append to holds an invalid blob");
        auto const bytes = decodeBase64Exact(entry->blob);
        auto const signature = strUnHex(entry->signature);
        if (!bytes || !signature)
            return runtimeError("The list to append to holds an invalid blob");
        // A server verifies every blob under the newest manifest it has seen.
        auto const age = entry->manifest ? manifestAge(*entry->manifest, current) : topManifestAge;
        if (!age)
            return std::unexpected(age.error());
        if (*age != ManifestAge::Current)
        {
            return runtimeError(
                "The list to append to holds a blob under an older manifest; sign its lists "
                "again with this token, without --append");
        }
        if (!verify(signingKey, makeSlice(*bytes), makeSlice(*signature)))
        {
            return runtimeError(
                "The list to append to holds a blob whose signature does not verify");
        }
        auto const published = blobList(*bytes);
        if (!published)
            return std::unexpected(published.error());
        highest = std::max(highest, published->sequence);
        if (published->expiration > now)
            kept.append(json);
    }
    if (kept.size() >= kMaxBlobs)
    {
        return runtimeError(std::format("The list to append to already holds {} blobs", kMaxBlobs));
    }
    // A server ignores a blob whose sequence is not above the one it holds.
    if (sequence <= highest)
    {
        return runtimeError(
            std::format(
                "The list to append has sequence {}; the document already holds sequence {}",
                sequence,
                highest));
    }
    return kept;
}

/**
 * What a blob is verified under: a manifest's signing key, sequence and
 * bytes.
 */
struct Signer
{
    PublicKey signingKey;
    std::uint32_t sequence;
    std::string serialized;
};

/**
 * A publisher and its document's top-level manifest.
 */
struct Publisher
{
    PublicKey masterKey;
    Signer top;
};

/**
 * The report verify_list prints, and the checks that fill it. The report is
 * `ok` exactly when it holds no error.
 */
class Report
{
private:
    json::Value json_{json::ValueType::Object};

public:
    Report()
    {
        json_["ok"] = true;
        json_["errors"] = json::Value(json::ValueType::Array);
    }

    /**
     * Gives up the report as verify_list prints it.
     */
    [[nodiscard]] json::Value
    take() &&
    {
        return std::move(json_);
    }

    void
    fail(std::string const& error)
    {
        json_["ok"] = false;
        json_["errors"].append(error);
    }

    /**
     * Runs every check of verifyList on @p list and fills the report.
     */
    void
    verifyDocument(
        json::Value const& list,
        std::optional<UnsignedList> const& expectedRoster,
        std::optional<PublicKey> const& expectedKey,
        std::uint32_t now);

    /**
     * Checks the document's `public_key` and `manifest`. Returns nothing when
     * the report is final.
     */
    [[nodiscard]] std::optional<Publisher>
    publisherManifest(json::Value const& list, std::optional<PublicKey> const& expectedKey);

    /**
     * The blobs of a version 1 or 2 document. Returns nothing when the report
     * is final.
     */
    [[nodiscard]] std::optional<std::vector<BlobEntry>>
    documentEntries(json::Value const& list, std::uint32_t version);

    /**
     * The manifest each blob applies on a server: its own, else the top-level
     * one. A blob whose own manifest is not usable is reported and takes the
     * top-level one.
     */
    [[nodiscard]] std::vector<Signer>
    effectiveManifests(std::vector<BlobEntry> const& entries, Publisher const& publisher);

    /**
     * The manifest every blob must be signed under: the newest of the
     * document's manifests, which are the top-level one and each blob's own.
     * A server verifies a blob under the newest manifest it holds, and one
     * that holds the top-level manifest refuses a blob that applies an older
     * one. A server that fetches the document for the first time must hold
     * the newest from blob 0 on, and it keeps the first of two manifests of
     * one sequence.
     */
    [[nodiscard]] Signer
    newestManifest(std::vector<Signer> const& effective, Publisher const& publisher);

    /**
     * Parses a blob and adds its fields to the report's `blobs`. Returns
     * nothing if the blob does not parse.
     */
    [[nodiscard]] std::optional<UnsignedList>
    blobContents(std::string const& data, std::string_view where, std::uint32_t now);
};

std::optional<Publisher>
Report::publisherManifest(json::Value const& list, std::optional<PublicKey> const& expectedKey)
{
    if (!list.isMember(jss::public_key) || !list[jss::public_key].isString() ||
        !list.isMember(jss::manifest) || !list[jss::manifest].isString())
    {
        fail(R"("public_key" and "manifest" must be strings)");
        return std::nullopt;
    }

    auto const manifest = parseManifest(list[jss::manifest].asString());
    if (!manifest)
    {
        fail("\"manifest\" does not deserialize and verify");
        return std::nullopt;
    }
    json_[jss::public_key] = strHex(manifest->masterKey);
    json_["manifest_sequence"] = manifest->sequence;

    // The deserializeManifest function gives a revocation no signing key and
    // every other manifest one.
    if (!manifest->signingKey)
    {
        fail("the publisher's master key is revoked");
        return std::nullopt;
    }

    if (auto const declared = parseHexKey(list[jss::public_key].asString());
        !declared || *declared != manifest->masterKey)
        fail("\"public_key\" is not the manifest's master key");
    if (expectedKey && *expectedKey != manifest->masterKey)
        fail("the master key is not the expected key");
    return Publisher{
        .masterKey = manifest->masterKey,
        .top =
            Signer{
                .signingKey = *manifest->signingKey,
                .sequence = manifest->sequence,
                .serialized = manifest->serialized,
            },
    };
}

std::optional<std::vector<BlobEntry>>
Report::documentEntries(json::Value const& list, std::uint32_t version)
{
    if (version == kListVersion1)
    {
        if (!list.isMember(jss::blob) || !list[jss::blob].isString() ||
            !list.isMember(jss::signature) || !list[jss::signature].isString() ||
            list.isMember(jss::blobs_v2))
        {
            fail(R"(a version 1 list needs "blob" and "signature" and no "blobs_v2")");
            return std::nullopt;
        }
        std::vector<BlobEntry> entries(1);
        entries.front().blob = list[jss::blob].asString();
        entries.front().signature = list[jss::signature].asString();
        return entries;
    }

    if (!list.isMember(jss::blobs_v2) || !list[jss::blobs_v2].isArray() ||
        list[jss::blobs_v2].size() == 0 || list[jss::blobs_v2].size() > kMaxBlobs ||
        list.isMember(jss::blob) || list.isMember(jss::signature))
    {
        fail(
            std::format(
                R"(a version 2 list needs 1 to {} "blobs_v2" entries and no top-level "blob")",
                kMaxBlobs));
        return std::nullopt;
    }
    std::vector<BlobEntry> entries;
    entries.reserve(list[jss::blobs_v2].size());
    for (auto const& json : list[jss::blobs_v2])
    {
        auto entry = blobEntry(json);
        if (!entry)
        {
            fail(
                "every \"blobs_v2\" entry needs \"blob\" and \"signature\" strings and "
                "an optional \"manifest\" string");
            return std::nullopt;
        }
        entries.push_back(std::move(*entry));
    }
    return entries;
}

std::vector<Signer>
Report::effectiveManifests(std::vector<BlobEntry> const& entries, Publisher const& publisher)
{
    std::vector<Signer> effective;
    effective.reserve(entries.size());
    for (std::size_t index = 0; index < entries.size(); ++index)
    {
        effective.push_back(publisher.top);
        auto const& manifest = entries[index].manifest;
        if (!manifest)
            continue;
        if (auto const own = parseManifest(*manifest);
            !own || own->masterKey != publisher.masterKey)
        {
            fail(std::format("blob {}: its \"manifest\" is not this publisher's", index));
        }
        else if (!own->signingKey)
        {
            fail(
                std::format("blob {}: its \"manifest\" revokes the publisher's master key", index));
        }
        else
        {
            effective.back() = Signer{
                .signingKey = *own->signingKey,
                .sequence = own->sequence,
                .serialized = own->serialized,
            };
        }
    }
    return effective;
}

Signer
Report::newestManifest(std::vector<Signer> const& effective, Publisher const& publisher)
{
    auto const& newestApplied = *std::ranges::max_element(effective, {}, &Signer::sequence);
    auto const& newest =
        publisher.top.sequence >= newestApplied.sequence ? publisher.top : newestApplied;
    for (std::size_t index = 0; index < effective.size(); ++index)
    {
        if (effective[index].sequence == newest.sequence &&
            effective[index].serialized != newest.serialized)
        {
            fail(
                std::format(
                    "blob {}: its manifest has sequence {}, as another manifest of the document "
                    "has",
                    index,
                    newest.sequence));
        }
    }
    if (effective.front().sequence != newest.sequence)
    {
        fail(
            std::format(
                "blob 0: its manifest has sequence {}, below the document's newest, {}; a server "
                "that holds the newest refuses the blob",
                effective.front().sequence,
                newest.sequence));
    }
    return newest;
}

std::optional<UnsignedList>
Report::blobContents(std::string const& data, std::string_view where, std::uint32_t now)
{
    auto& found = json_["blobs"].append(json::Value(json::ValueType::Object));
    auto list = parsedList(data);
    if (!list)
    {
        fail(std::format("{}: {}", where, list.error().message));
        return std::nullopt;
    }

    found[jss::sequence] = list->sequence;
    if (auto const& effective = list->effective)
        found[jss::effective] = *effective;
    found[jss::expiration] = list->expiration;
    found[jss::validators] = unsafeCast<json::UInt>(list->validators.size());
    found["expired"] = list->expiration <= now;
    if (list->expiration <= now)
        fail(std::format("{}: expired", where));
    return std::move(*list);
}

void
Report::verifyDocument(
    json::Value const& list,
    std::optional<UnsignedList> const& expectedRoster,
    std::optional<PublicKey> const& expectedKey,
    std::uint32_t now)
{
    if (!list.isObject())
    {
        fail("the list is not a JSON object");
        return;
    }

    auto const version = listInteger(list, jss::version);
    if (!version || (*version != kListVersion1 && *version != kListVersion2))
    {
        fail("\"version\" must be 1 or 2");
        return;
    }
    json_[jss::version] = *version;

    auto const publisher = publisherManifest(list, expectedKey);
    if (!publisher)
        return;

    auto const entries = documentEntries(list, *version);
    if (!entries)
    {
        json_["signing_key"] = strHex(publisher->top.signingKey);
        return;
    }

    auto const newest = newestManifest(effectiveManifests(*entries, *publisher), *publisher);
    json_["signing_key"] = strHex(newest.signingKey);
    json_["manifest_sequence"] = newest.sequence;

    std::optional<std::set<PublicKey>> want;
    if (expectedRoster)
        want.emplace(expectedRoster->validators.begin(), expectedRoster->validators.end());

    json_["blobs"] = json::Value(json::ValueType::Array);
    // The sequence and index of the last blob that parsed, for the order check.
    std::optional<std::pair<std::uint32_t, std::size_t>> previous;
    for (std::size_t index = 0; index < entries->size(); ++index)
    {
        auto const& entry = (*entries)[index];
        auto const where = std::format("blob {}", index);
        auto const data = base64Decode(entry.blob);
        if (auto const signature = strUnHex(entry.signature);
            !signature || !verify(newest.signingKey, makeSlice(data), makeSlice(*signature)))
            fail(std::format("{}: the signature does not verify under the signing key", where));

        auto const parsed = blobContents(data, where, now);
        if (!parsed)
            continue;
        if (previous && parsed->sequence <= previous->first)
            fail(std::format("{}: \"sequence\" is not above blob {}'s", where, previous->second));
        previous.emplace(parsed->sequence, index);
        if (want)
        {
            std::set<PublicKey> const listed(parsed->validators.begin(), parsed->validators.end());
            if (listed != *want)
                fail(std::format("{}: the validators differ from the expected list", where));
        }
    }
}

}  // namespace

Expected<UnsignedList>
parseUnsignedList(std::string const& text)
{
    auto const document = parseObject(text);
    if (!document)
        return std::unexpected(document.error());
    return checkedList(to_string(*document), *document);
}

Expected<UnsignedList>
loadUnsignedList(std::filesystem::path const& file)
{
    auto const text = readFile(file);
    if (!text)
        return std::unexpected(text.error());
    return parseUnsignedList(*text);
}

Expected<void>
requireUnexpired(UnsignedList const& list, std::uint32_t now)
{
    if (list.expiration <= now)
    {
        return runtimeError(
            R"(The list's "expiration" is not after now; a server would take it as expired)");
    }
    return {};
}

Expected<json::Value>
makeSignedList(
    Manifest const& manifest,
    UnsignedList const& list,
    std::string const& signatureHex,
    unsigned version,
    std::optional<json::Value> const& append,
    std::uint32_t now)
{
    if (auto const unexpired = requireUnexpired(list, now); !unexpired)
        return std::unexpected(unexpired.error());
    if (version != kListVersion1 && version != kListVersion2)
        return runtimeError("Unsupported list version");
    if (version == kListVersion1 && append)
        return runtimeError("A version 1 list holds one blob; use version 2 to append");
    if (!manifest.signingKey)
        return runtimeError("The token holds an invalid manifest");

    json::Value document(json::ValueType::Object);
    document[jss::manifest] = base64Encode(manifest.serialized);
    document[jss::public_key] = strHex(manifest.masterKey);
    document[jss::version] = unsafeCast<int>(version);

    auto const blob = base64Encode(list.bytes);
    if (version == kListVersion1)
    {
        document[jss::blob] = blob;
        document[jss::signature] = signatureHex;
        return document;
    }

    document[jss::blobs_v2] = json::Value(json::ValueType::Array);
    if (append)
    {
        auto kept = blobsToKeep(*append, manifest, *manifest.signingKey, list.sequence, now);
        if (!kept)
            return std::unexpected(kept.error());
        document[jss::blobs_v2] = std::move(*kept);
    }
    json::Value entry(json::ValueType::Object);
    entry[jss::blob] = blob;
    entry[jss::signature] = signatureHex;
    document[jss::blobs_v2].append(entry);
    return document;
}

json::Value
verifyList(
    json::Value const& list,
    std::optional<UnsignedList> const& expectedRoster,
    std::optional<PublicKey> const& expectedKey,
    std::uint32_t now)
{
    Report report;
    report.verifyDocument(list, expectedRoster, expectedKey, now);
    return std::move(report).take();
}

}  // namespace xrpl::tools
