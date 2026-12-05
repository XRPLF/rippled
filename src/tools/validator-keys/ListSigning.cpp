#include <tools/validator-keys/ListSigning.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/Manifest.h>

#include <boost/algorithm/string.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace xrpl::tools {

namespace {

// A version 2 document holds at most this many blobs.
constexpr std::size_t kMaxBlobs = 5;
// The largest value a server reads for sequence, expiration and effective.
constexpr std::int64_t kMaxListInteger = 2147483647;
constexpr std::size_t kMaxListBytes = 4 * 1024 * 1024;

// The base64 lines of a config-style block, without its section header or
// comment lines.
[[nodiscard]] std::vector<std::string>
base64Lines(std::string const& text)
{
    std::vector<std::string> lines;
    boost::split(lines, text, boost::is_any_of("\n"));
    for (auto& line : lines)
        boost::trim(line);
    std::erase_if(lines, [](std::string const& line) {
        return line.empty() || line.front() == '#' || line.front() == '[';
    });
    return lines;
}

// An integer field as a server reads it: type Int, so at most 2147483647.
[[nodiscard]] std::optional<std::uint32_t>
listInteger(json::Value const& obj, char const* name)
{
    if (!obj.isMember(name) || !obj[name].isInt() || obj[name].asInt() < 0)
        return std::nullopt;
    return obj[name].asUInt();
}

std::string
integerError(char const* name, std::int64_t least)
{
    return std::string("\"") + name + "\" must be an integer from " + std::to_string(least) +
        " to " + std::to_string(kMaxListInteger);
}

// Field checks over a parsed list; @p bytes are the bytes signed for it.
UnsignedList
checkedList(std::string bytes, json::Value const& jv)
{
    UnsignedList list;
    list.bytes = std::move(bytes);

    auto const sequence = listInteger(jv, jss::sequence);
    if (!sequence || *sequence == 0)
        Throw<std::runtime_error>(integerError(jss::sequence, 1));
    list.sequence = *sequence;

    // A server takes a missing effective time as 0 and needs expiration after it.
    auto const expiration = listInteger(jv, jss::expiration);
    if (!expiration || *expiration == 0)
        Throw<std::runtime_error>(integerError(jss::expiration, 1));
    list.expiration = *expiration;

    if (jv.isMember(jss::effective))
    {
        auto const effective = listInteger(jv, jss::effective);
        if (!effective)
            Throw<std::runtime_error>(integerError(jss::effective, 0));
        if (*effective >= list.expiration)
            Throw<std::runtime_error>(R"("effective" must be earlier than "expiration")");
        list.effective = effective;
    }

    if (!jv.isMember(jss::validators) || !jv[jss::validators].isArray() ||
        jv[jss::validators].size() == 0)
        Throw<std::runtime_error>("\"validators\" must be a non-empty array");

    std::set<PublicKey> seen;
    for (auto const& entry : jv[jss::validators])
    {
        if (!entry.isObject() || !entry.isMember(jss::validation_public_key) ||
            !entry[jss::validation_public_key].isString())
            Throw<std::runtime_error>("every validator needs a \"validation_public_key\" string");

        auto const keyText = entry[jss::validation_public_key].asString();
        auto const key = parseHexKey(keyText);
        if (!key)
        {
            Throw<std::runtime_error>(
                "\"validation_public_key\" is not a hex public key: " + keyText);
        }
        // A server counts each entry toward the key's publisher count
        // (ValidatorList::updatePublisherList), so a repeat would count one
        // publisher twice against the list threshold.
        if (!seen.insert(*key).second)
            Throw<std::runtime_error>("\"validators\" lists " + keyText + " more than once");

        if (entry.isMember(jss::manifest))
        {
            if (!entry[jss::manifest].isString())
                Throw<std::runtime_error>("\"manifest\" must be a base64 string for " + keyText);
            auto const m = parseManifest(entry[jss::manifest].asString());
            if (!m)
                Throw<std::runtime_error>("\"manifest\" does not verify for " + keyText);
            if (m->masterKey != *key)
                Throw<std::runtime_error>("\"manifest\" belongs to another key than " + keyText);
        }

        list.validators.push_back(*key);
    }

    return list;
}

[[nodiscard]] json::Value
parseObject(std::string const& text)
{
    json::Reader reader;
    json::Value jv;
    if (!reader.parse(text, jv) || !jv.isObject())
        Throw<std::runtime_error>("Not a JSON object");
    return jv;
}

// A published blob's list, checked as an unsigned list is: the tool copies only
// a blob it would sign itself.
[[nodiscard]] UnsignedList
blobList(std::string const& blobBytes)
{
    try
    {
        return checkedList(blobBytes, parseObject(blobBytes));
    }
    catch (std::runtime_error const& e)
    {
        Throw<std::runtime_error>(
            "The list to append to holds an invalid blob: " + std::string(e.what()));
    }
}

// One blob of a published list: a version 1 document's own, or one entry of
// `blobs_v2`.
struct BlobEntry
{
    std::string blob;
    std::string signature;
    std::optional<std::string> manifest;
};

// Reads a `blobs_v2` entry as a server does: an object with `blob` and
// `signature` strings and an optional `manifest` string.
[[nodiscard]] std::optional<BlobEntry>
blobEntry(json::Value const& entry)
{
    if (!entry.isObject() || !entry.isMember(jss::blob) || !entry[jss::blob].isString() ||
        !entry.isMember(jss::signature) || !entry[jss::signature].isString() ||
        (entry.isMember(jss::manifest) && !entry[jss::manifest].isString()))
        return std::nullopt;
    BlobEntry result{
        .blob = entry[jss::blob].asString(),
        .signature = entry[jss::signature].asString(),
        .manifest = std::nullopt,
    };
    if (entry.isMember(jss::manifest))
        result.manifest = entry[jss::manifest].asString();
    return result;
}

// Whether a manifest in the document to append to is the token's. A server
// that applied a manifest rejects an older or equal one, and with it every
// blob signed under it, so any other manifest must be older. It must also
// verify for the same master key, or its blobs were never the publisher's.
[[nodiscard]] bool
isCurrentManifest(std::string const& base64, Manifest const& current)
{
    auto const published = parseManifest(base64);
    if (!published)
        Throw<std::runtime_error>("The list to append to holds an invalid manifest");
    if (published->serialized == current.serialized)
        return true;
    if (published->masterKey != current.masterKey)
        Throw<std::runtime_error>("The list to append to holds a manifest for another master key");
    if (!published->signingKey)
        Throw<std::runtime_error>("The list to append to holds an invalid manifest");
    if (published->sequence >= current.sequence)
    {
        Throw<std::runtime_error>(
            "The list to append to was signed under manifest sequence " +
            std::to_string(published->sequence) +
            "; append with a token whose manifest sequence is higher");
    }
    return false;
}

// The blobs of the version 2 document @p existing that a list of @p sequence
// can be appended to: every blob is signed under @p current, and those that
// have not expired at @p now are returned.
[[nodiscard]] json::Value
appendableBlobs(
    json::Value const& existing,
    Manifest const& current,
    PublicKey const& signingKey,
    std::uint32_t sequence,
    std::uint32_t now)
{
    if (!existing.isObject() || !existing.isMember(jss::version) ||
        !existing[jss::version].isInt() || existing[jss::version].asInt() != 2 ||
        !existing.isMember(jss::blobs_v2) || !existing[jss::blobs_v2].isArray() ||
        !existing.isMember(jss::manifest) || !existing[jss::manifest].isString())
        Throw<std::runtime_error>("The list to append to is not a version 2 list");
    if (!existing.isMember(jss::public_key) || !existing[jss::public_key].isString() ||
        !boost::iequals(existing[jss::public_key].asString(), strHex(current.masterKey)))
        Throw<std::runtime_error>("The list to append to belongs to another master key");

    bool const topCurrent = isCurrentManifest(existing[jss::manifest].asString(), current);

    // A server ignores an expired blob and verify_list fails a document
    // holding one, so expired blobs are left out; their sequences still
    // bound the appended list's.
    json::Value kept(json::ValueType::Array);
    std::uint32_t highest = 0;
    for (auto const& json : existing[jss::blobs_v2])
    {
        auto const entry = blobEntry(json);
        if (!entry)
            Throw<std::runtime_error>("The list to append to holds an invalid blob");
        auto const bytes = decodeBase64Exact(entry->blob);
        auto const signature = strUnHex(entry->signature);
        if (!bytes || !signature)
            Throw<std::runtime_error>("The list to append to holds an invalid blob");
        // A server verifies every blob under the newest manifest it has seen.
        if (!(entry->manifest ? isCurrentManifest(*entry->manifest, current) : topCurrent))
        {
            Throw<std::runtime_error>(
                "The list to append to holds a blob under an older manifest; sign its lists "
                "again with this token, without --append");
        }
        if (!verify(signingKey, makeSlice(*bytes), makeSlice(*signature)))
        {
            Throw<std::runtime_error>(
                "The list to append to holds a blob whose signature does not verify");
        }
        auto const published = blobList(*bytes);
        highest = std::max(highest, published.sequence);
        if (published.expiration > now)
            kept.append(json);
    }
    if (kept.size() >= kMaxBlobs)
    {
        Throw<std::runtime_error>(
            "The list to append to already holds " + std::to_string(kMaxBlobs) + " blobs");
    }
    // A server ignores a blob whose sequence is not above the one it holds.
    if (sequence <= highest)
    {
        Throw<std::runtime_error>(
            "The list to append has sequence " + std::to_string(sequence) +
            "; the document already holds sequence " + std::to_string(highest));
    }
    return kept;
}

// The report verify_list prints.
struct Report
{
    json::Value json{json::ValueType::Object};

    Report()
    {
        json["ok"] = true;
        json["errors"] = json::Value(json::ValueType::Array);
    }

    void
    fail(std::string const& error)
    {
        json["ok"] = false;
        json["errors"].append(error);
    }
};

// What a blob is verified under: a manifest's signing key, sequence and
// bytes.
struct Signer
{
    PublicKey signingKey;
    std::uint32_t sequence;
    std::string serialized;
};

// A publisher and its document's top-level manifest.
struct Publisher
{
    PublicKey masterKey;
    Signer top;
};

// Checks the document's `public_key` and `manifest`. Returns nothing when the
// report is final.
[[nodiscard]] std::optional<Publisher>
publisherManifest(
    json::Value const& list,
    std::optional<PublicKey> const& expectedKey,
    Report& report)
{
    if (!list.isMember(jss::public_key) || !list[jss::public_key].isString() ||
        !list.isMember(jss::manifest) || !list[jss::manifest].isString())
    {
        report.fail(R"("public_key" and "manifest" must be strings)");
        return std::nullopt;
    }

    auto manifest = parseManifest(list[jss::manifest].asString());
    if (!manifest)
    {
        report.fail("\"manifest\" does not deserialize and verify");
        return std::nullopt;
    }
    report.json[jss::public_key] = strHex(manifest->masterKey);
    report.json["manifest_sequence"] = manifest->sequence;

    if (manifest->revoked() || !manifest->signingKey)
    {
        report.fail("the publisher's master key is revoked");
        return std::nullopt;
    }

    auto const declared = parseHexKey(list[jss::public_key].asString());
    if (!declared || *declared != manifest->masterKey)
        report.fail("\"public_key\" is not the manifest's master key");
    if (expectedKey && *expectedKey != manifest->masterKey)
        report.fail("the master key is not the expected key");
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

// The blobs of a version 1 or 2 document. Returns nothing when the report is
// final.
[[nodiscard]] std::optional<std::vector<BlobEntry>>
documentEntries(json::Value const& list, std::uint32_t version, Report& report)
{
    if (version == 1)
    {
        if (!list.isMember(jss::blob) || !list[jss::blob].isString() ||
            !list.isMember(jss::signature) || !list[jss::signature].isString() ||
            list.isMember(jss::blobs_v2))
        {
            report.fail(R"(a version 1 list needs "blob" and "signature" and no "blobs_v2")");
            return std::nullopt;
        }
        return std::vector<BlobEntry>{{
            .blob = list[jss::blob].asString(),
            .signature = list[jss::signature].asString(),
            .manifest = std::nullopt,
        }};
    }

    if (!list.isMember(jss::blobs_v2) || !list[jss::blobs_v2].isArray() ||
        list[jss::blobs_v2].size() == 0 || list[jss::blobs_v2].size() > kMaxBlobs ||
        list.isMember(jss::blob) || list.isMember(jss::signature))
    {
        report.fail(
            "a version 2 list needs 1 to " + std::to_string(kMaxBlobs) +
            R"( "blobs_v2" entries and no top-level "blob")");
        return std::nullopt;
    }
    std::vector<BlobEntry> entries;
    entries.reserve(list[jss::blobs_v2].size());
    for (auto const& json : list[jss::blobs_v2])
    {
        auto entry = blobEntry(json);
        if (!entry)
        {
            report.fail(
                "every \"blobs_v2\" entry needs \"blob\" and \"signature\" strings and "
                "an optional \"manifest\" string");
            return std::nullopt;
        }
        entries.push_back(std::move(*entry));
    }
    return entries;
}

// The manifest each blob applies on a server: its own, else the top-level
// one. A blob whose own manifest is not usable is reported and takes the
// top-level one.
[[nodiscard]] std::vector<Signer>
effectiveManifests(
    std::vector<BlobEntry> const& entries,
    Publisher const& publisher,
    Report& report)
{
    std::vector<Signer> effective;
    effective.reserve(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        auto const where = "blob " + std::to_string(i);
        effective.push_back(publisher.top);
        if (!entries[i].manifest)
            continue;
        auto const own = parseManifest(*entries[i].manifest);
        if (!own || own->masterKey != publisher.masterKey)
        {
            report.fail(where + ": its \"manifest\" is not this publisher's");
        }
        else if (own->revoked() || !own->signingKey)
        {
            report.fail(where + ": its \"manifest\" revokes the publisher's master key");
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

// The manifest every blob must be signed under. A server verifies a blob
// under the newest manifest it holds, so that is the newest one the blobs
// apply; a server that fetches the document for the first time must hold it
// from blob 0 on, and it keeps the first of two manifests of one sequence.
[[nodiscard]] Signer
newestManifest(std::vector<Signer> const& effective, Report& report)
{
    auto const& newest = *std::ranges::max_element(effective, {}, &Signer::sequence);
    for (std::size_t i = 0; i < effective.size(); ++i)
    {
        auto const where = "blob " + std::to_string(i);
        if (effective[i].sequence == newest.sequence &&
            effective[i].serialized != newest.serialized)
        {
            report.fail(
                where + ": its manifest has sequence " + std::to_string(newest.sequence) +
                ", as another manifest of the document has");
        }
    }
    if (effective.front().sequence != newest.sequence)
    {
        report.fail(
            "blob 0: its manifest has sequence " + std::to_string(effective.front().sequence) +
            ", below the document's newest, " + std::to_string(newest.sequence) +
            "; a server that holds the newest refuses the blob");
    }
    return newest;
}

// Parses a blob and reports its fields; nothing if it does not parse.
[[nodiscard]] std::optional<UnsignedList>
blobContents(
    std::string const& data,
    std::string const& where,
    std::uint32_t now,
    json::Value& found,
    Report& report)
{
    std::optional<UnsignedList> parsed;
    try
    {
        parsed = checkedList(data, parseObject(data));
    }
    catch (std::runtime_error const& e)
    {
        report.fail(where + ": " + e.what());
        return std::nullopt;
    }

    found[jss::sequence] = parsed->sequence;
    if (parsed->effective)
        found[jss::effective] = *parsed->effective;
    found[jss::expiration] = parsed->expiration;
    found[jss::validators] = json::UInt(parsed->validators.size());
    found["expired"] = parsed->expiration <= now;
    if (parsed->expiration <= now)
        report.fail(where + ": expired");
    return parsed;
}

}  // namespace

std::string
readFile(std::filesystem::path const& file)
{
    std::error_code ec;
    auto text = getFileContents(ec, file, kMaxListBytes);
    if (ec == std::errc::file_too_large)
    {
        Throw<std::runtime_error>(
            "File is larger than " + std::to_string(kMaxListBytes) + " bytes: " + file.string());
    }
    if (ec)
        Throw<std::runtime_error>("Failed to open file: " + file.string());
    return text;
}

std::optional<Manifest>
parseManifest(std::string const& base64)
{
    if (base64.size() > kMaxManifestBase64)
        return std::nullopt;
    auto m = deserializeManifest(base64Decode(base64));
    if (!m || !m->verify())
        return std::nullopt;
    return m;
}

std::optional<PublicKey>
parseHexKey(std::string const& hex)
{
    auto const bytes = strUnHex(hex);
    if (!bytes)
        return std::nullopt;
    auto const slice = makeSlice(*bytes);
    if (!publicKeyType(slice))
        return std::nullopt;
    return PublicKey(slice);
}

std::optional<std::string>
decodeBase64Exact(std::string const& data)
{
    auto bytes = base64Decode(data);
    if (base64Encode(bytes) != data)
        return std::nullopt;
    return bytes;
}

ValidatorToken
loadTokenFile(std::filesystem::path const& tokenFile)
{
    auto const token = loadValidatorToken(base64Lines(readFile(tokenFile)));
    if (!token)
        Throw<std::runtime_error>("Not a validator token: " + tokenFile.string());
    return *token;
}

Manifest
loadManifestFile(std::filesystem::path const& manifestFile)
{
    auto const lines = base64Lines(readFile(manifestFile));
    auto m = parseManifest(boost::join(lines, ""));
    if (!m)
        Throw<std::runtime_error>("Not a valid manifest: " + manifestFile.string());
    return std::move(*m);
}

UnsignedList
parseUnsignedList(std::string const& text)
{
    auto const jv = parseObject(text);
    return checkedList(to_string(jv), jv);
}

UnsignedList
loadUnsignedList(std::filesystem::path const& file)
{
    return parseUnsignedList(readFile(file));
}

void
requireUnexpired(UnsignedList const& list, std::uint32_t now)
{
    if (list.expiration <= now)
    {
        Throw<std::runtime_error>(
            R"(The list's "expiration" is not after now; a server would take it as expired)");
    }
}

std::string
signList(UnsignedList const& list, PublicKey const& signingKey, SecretKey const& signingSecret)
{
    return strHex(sign(signingKey, signingSecret, makeSlice(list.bytes)));
}

json::Value
makeSignedList(
    Manifest const& manifest,
    UnsignedList const& list,
    std::string const& signatureHex,
    unsigned version,
    std::optional<json::Value> const& append,
    std::uint32_t now)
{
    requireUnexpired(list, now);
    if (version != 1 && version != 2)
        Throw<std::runtime_error>("Unsupported list version");
    if (version == 1 && append)
        Throw<std::runtime_error>("A version 1 list holds one blob; use version 2 to append");
    if (!manifest.signingKey)
        Throw<std::runtime_error>("The token holds an invalid manifest");

    json::Value jv(json::ValueType::Object);
    jv[jss::manifest] = base64Encode(manifest.serialized);
    jv[jss::public_key] = strHex(manifest.masterKey);
    jv[jss::version] = unsafeCast<int>(version);

    auto const blob = base64Encode(list.bytes);
    if (version == 1)
    {
        jv[jss::blob] = blob;
        jv[jss::signature] = signatureHex;
        return jv;
    }

    jv[jss::blobs_v2] = append
        ? appendableBlobs(*append, manifest, *manifest.signingKey, list.sequence, now)
        : json::Value(json::ValueType::Array);
    json::Value entry(json::ValueType::Object);
    entry[jss::blob] = blob;
    entry[jss::signature] = signatureHex;
    jv[jss::blobs_v2].append(entry);
    return jv;
}

std::uint32_t
netClockNow()
{
    using namespace std::chrono;
    auto const since1970 = duration_cast<seconds>(system_clock::now().time_since_epoch());
    auto const count = (since1970 - kEpochOffset).count();
    if (count < 0 || count > std::numeric_limits<std::uint32_t>::max())
        Throw<std::runtime_error>("The system clock is outside the range of network time");
    return unsafeCast<std::uint32_t>(count);
}

json::Value
verifyList(
    json::Value const& list,
    std::optional<UnsignedList> const& expectedRoster,
    std::optional<PublicKey> const& expectedKey,
    std::uint32_t now)
{
    Report report;
    if (!list.isObject())
    {
        report.fail("the list is not a JSON object");
        return std::move(report.json);
    }

    auto const version = listInteger(list, jss::version);
    if (!version || (*version != 1 && *version != 2))
    {
        report.fail("\"version\" must be 1 or 2");
        return std::move(report.json);
    }
    report.json[jss::version] = *version;

    auto const publisher = publisherManifest(list, expectedKey, report);
    if (!publisher)
        return std::move(report.json);

    auto const entries = documentEntries(list, *version, report);
    if (!entries)
    {
        report.json["signing_key"] = strHex(publisher->top.signingKey);
        return std::move(report.json);
    }

    auto const newest = newestManifest(effectiveManifests(*entries, *publisher, report), report);
    report.json["signing_key"] = strHex(newest.signingKey);
    report.json["manifest_sequence"] = newest.sequence;

    std::optional<std::set<PublicKey>> want;
    if (expectedRoster)
        want.emplace(expectedRoster->validators.begin(), expectedRoster->validators.end());

    report.json["blobs"] = json::Value(json::ValueType::Array);
    // The sequence and index of the last blob that parsed, for the order check.
    std::optional<std::pair<std::uint32_t, std::size_t>> previous;
    for (std::size_t i = 0; i < entries->size(); ++i)
    {
        auto const& entry = (*entries)[i];
        auto const where = "blob " + std::to_string(i);
        auto const sig = strUnHex(entry.signature);
        auto const data = base64Decode(entry.blob);
        if (!sig || !verify(newest.signingKey, makeSlice(data), makeSlice(*sig)))
            report.fail(where + ": the signature does not verify under the signing key");

        json::Value found(json::ValueType::Object);
        if (auto const parsed = blobContents(data, where, now, found, report))
        {
            if (previous && parsed->sequence <= previous->first)
            {
                report.fail(
                    where + ": \"sequence\" is not above blob " + std::to_string(previous->second) +
                    "'s");
            }
            previous.emplace(parsed->sequence, i);
            if (want &&
                std::set<PublicKey>(parsed->validators.begin(), parsed->validators.end()) != *want)
                report.fail(where + ": the validators differ from the expected list");
        }
        report.json["blobs"].append(found);
    }
    return std::move(report.json);
}

}  // namespace xrpl::tools
