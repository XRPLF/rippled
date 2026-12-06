#include <tools/validator-keys/Commands.h>

#include <tools/validator-keys/Error.h>
#include <tools/validator-keys/Files.h>
#include <tools/validator-keys/ListSigning.h>
#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <boost/algorithm/string/trim.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <istream>
#include <limits>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace xrpl::tools {

namespace {

/**
 * The signing key type of a token when --token-key-type is not given.
 */
constexpr KeyType kDefaultTokenKeyType = KeyType::Secp256k1;

constexpr std::string_view kForPublishers =
    "This token's signing key is ed25519: it is for sign_list --token-file; "
    "xrpld loads only secp256k1 validator tokens";

using Args = std::vector<std::string>;

struct Context
{
    ToolOptions const& options;
    std::istream& in;
    std::ostream& out;
    std::ostream& err;
    Clock clock;
};

/**
 * Where a command's result goes: the file named by `--out`, replaced whole
 * once the command has succeeded, or the output stream. The file is prepared
 * before the command changes any state so an unwritable path fails first.
 */
class Output
{
private:
    // Unset when the result goes to the output stream.
    std::optional<TempFile> file_;
    std::ostream& out_;

public:
    /**
     * `input` is a file the command reads besides those in the options:
     * `--out` may not name any input except `--append`, whose document the
     * output replaces once it is complete.
     */
    [[nodiscard]] static Expected<Output>
    create(
        Context const& ctx,
        std::optional<std::filesystem::path> const& input = std::nullopt,
        FileMode mode = FileMode::OwnerOnly);

    /**
     * A config block in lines of kBlockLineLength characters; an ed25519
     * token is for list signing, since xrpld loads only secp256k1 validator
     * tokens.
     */
    [[nodiscard]] Expected<void>
    block(
        std::string_view section,
        std::string_view publicKey,
        std::string_view body,
        std::optional<KeyType> tokenKeyType);

    /**
     * A base64 manifest alone: the file a list publisher names with --manifest-file.
     */
    [[nodiscard]] Expected<void>
    manifest(std::string_view base64)
    {
        if (!file_)
        {
            out_ << std::format(
                        "The manifest for a validator-list publisher; save it and pass it to\n"
                        "sign_list with --manifest-file:\n\n{}",
                        base64)
                 << std::endl;
            return {};
        }
        return write(*file_, std::format("{}\n", base64), "The manifest");
    }

    [[nodiscard]] Expected<void>
    json(json::Value const& document);

private:
    explicit Output(std::ostream& out) : out_(out)
    {
    }

    [[nodiscard]] Expected<void>
    write(TempFile& file, std::string_view text, std::string_view what)
    {
        if (auto const written = file.write(text); !written)
            return std::unexpected(written.error());
        if (auto const committed = file.commit(); !committed)
            return std::unexpected(committed.error());
        out_ << std::format("{} written to {}\n", what, file.target().string());
        return {};
    }
};

Expected<Output>
Output::create(Context const& ctx, std::optional<std::filesystem::path> const& input, FileMode mode)
{
    Output output(ctx.out);
    auto const& options = ctx.options;
    if (!options.outFile)
        return output;

    std::vector<std::filesystem::path> read;
    read.push_back(options.keyFile);
    if (input)
        read.push_back(*input);
    for (auto const* file : {&options.tokenFile, &options.manifestFile})
    {
        if (*file)
            read.push_back(**file);
    }
    if (std::ranges::any_of(read, [&options](std::filesystem::path const& file) {
            std::error_code error;
            return std::filesystem::equivalent(file, *options.outFile, error);
        }))
    {
        return runtimeError(
            std::format("--out names an input file: {}", options.outFile->string()));
    }

    auto file = TempFile::create(*options.outFile, "output file", mode);
    if (!file)
        return std::unexpected(file.error());
    output.file_.emplace(std::move(*file));
    return output;
}

Expected<void>
Output::block(
    std::string_view section,
    std::string_view publicKey,
    std::string_view body,
    std::optional<KeyType> tokenKeyType)
{
    std::string text = std::format("# validator public key: {}\n\n[{}]\n", publicKey, section);
    for (std::size_t offset = 0; offset < body.size(); offset += kBlockLineLength)
        text.append(body, offset, kBlockLineLength).push_back('\n');

    bool const isForPublishers = tokenKeyType == KeyType::Ed25519;
    if (!file_)
    {
        if (isForPublishers)
        {
            out_ << std::format("{}:\n\n", kForPublishers);
        }
        else
        {
            out_ << "Update xrpld.cfg file with these values and restart xrpld:\n\n";
        }
        out_ << text << std::endl;
        return {};
    }
    if (auto const written = write(*file_, text, std::format("[{}]", section)); !written)
        return std::unexpected(written.error());
    if (isForPublishers)
        out_ << std::format("{}\n", kForPublishers);
    return {};
}

Expected<void>
Output::json(json::Value const& document)
{
    auto const text = document.toStyledString();
    // The verify_list command and --append read at most this much.
    if (text.size() > kMaxFileBytes)
    {
        return runtimeError(std::format("The signed list is larger than {} bytes", kMaxFileBytes));
    }
    if (!file_)
    {
        out_ << text << std::endl;
        return {};
    }
    return write(*file_, text, "The list");
}

/**
 * Decodes a signature given as hex or base64. Only using it shows whether it
 * is right, so any string that decodes is accepted.
 */
[[nodiscard]] Expected<Blob>
decodeSignature(std::string_view data)
{
    if (auto const bytes = strUnHex(data))
        return *bytes;
    if (auto const bytes = decodeBase64Exact(data))
        return Blob(bytes->begin(), bytes->end());
    return runtimeError("Invalid signature encoding");
}

[[nodiscard]] Expected<json::Value>
readJsonFile(std::filesystem::path const& file)
{
    auto const text = readFile(file);
    if (!text)
        return std::unexpected(text.error());
    auto document = parseJson(*text);
    if (!document)
        return runtimeError(std::format("Not a JSON document: {}", file.string()));
    return std::move(*document);
}

[[nodiscard]] std::string
nodePublic(SigningKeys const& keys)
{
    return toBase58(TokenType::NodePublic, keys.publicKey());
}

void
storedNotice(std::filesystem::path const& keyFile, std::ostream& out)
{
    out << std::format(
        "Validator keys stored in {}\n\nThis file should be stored securely and not shared.\n\n",
        keyFile.string());
}

[[nodiscard]] Expected<SigningKeys>
loadUnrevoked(std::filesystem::path const& keyFile)
{
    auto keys = loadKeyFile(keyFile);
    if (!keys)
        return std::unexpected(keys.error());
    if (keys->isRevoked())
        return runtimeError("Operation error: The specified master key has been revoked!");
    return keys;
}

void
warnRevocation(SigningKeys const& keys, std::ostream& err)
{
    if (keys.isRevoked())
    {
        err << "WARNING: Validator keys have already been revoked!\n\n";
    }
    else
    {
        err << "WARNING: This will revoke your validator keys!\n\n";
    }
}

/**
 * Gets a signature from whoever holds a key outside the key file. The bytes
 * to sign go to stdout as one hex line, the first time one of a command's
 * signatures is asked for; each signature is one line of stdin.
 */
[[nodiscard]] Expected<Blob>
askSignature(Context const& ctx, Slice bytes, std::string_view holder, bool& asked)
{
    if (!std::exchange(asked, true))
        ctx.out << strHex(bytes) << std::endl;
    ctx.err << std::format(
                   "Sign the bytes above with the {} and enter the signature, as hex or base64:",
                   holder)
            << std::endl;
    std::string line;
    std::getline(ctx.in, line);
    boost::algorithm::trim(line);
    if (line.empty())
        return runtimeError("No signature given");
    return decodeSignature(line);
}

/**
 * A signer that asks for the signature of @p holder.
 */
[[nodiscard]] Signer
externalSigner(Context const& ctx, std::string_view holder, bool& asked)
{
    return [&ctx, holder, &asked](Slice bytes) { return askSignature(ctx, bytes, holder, asked); };
}

[[nodiscard]] Expected<void>
emitAttestation(SigningKeys const& keys, Context const& ctx)
{
    if (!keys.domain())
    {
        ctx.out << "No attestation is necessary if no domain is specified!\n"
                   "If you have an attestation in your xrp-ledger.toml\n"
                   "you should remove it at this time.\n";
        return {};
    }
    // The text before the signature is written first: signing can fail.
    ctx.out << std::format(
        "The domain attestation for validator {} is:\n\n"
        "attestation=\"",
        nodePublic(keys));
    auto const signature = keys.sign(keys.attestationData());
    if (!signature)
        return std::unexpected(signature.error());
    ctx.out << std::format(
        "{}\"\n\n"
        "You should include it in your xrp-ledger.toml file in the\n"
        "section for this validator.\n",
        *signature);
    return {};
}

[[nodiscard]] Expected<int>
cmdCreateKeys(Args const&, Context const& ctx)
{
    SigningKeys const keys(
        ctx.options.keyType.value_or(KeyType::Ed25519), ctx.options.tokenSequence.value_or(0));
    if (auto const created = createKeyFile(ctx.options.keyFile, keys); !created)
        return std::unexpected(created.error());
    storedNotice(ctx.options.keyFile, ctx.out);
    return EXIT_SUCCESS;
}

[[nodiscard]] Expected<int>
cmdCreateExternal(Args const& args, Context const& ctx)
{
    auto const publicKey = parsePublicKey(args[0]);
    if (!publicKey)
        return std::unexpected(publicKey.error());
    SigningKeys const keys(*publicKey, ctx.options.tokenSequence.value_or(0));
    if (auto const created = createKeyFile(ctx.options.keyFile, keys); !created)
        return std::unexpected(created.error());
    storedNotice(ctx.options.keyFile, ctx.out);
    return EXIT_SUCCESS;
}

[[nodiscard]] Expected<int>
cmdCreateToken(Args const&, Context const& ctx)
{
    if (ctx.options.signingKey && ctx.options.tokenKeyType)
        return usageError("Syntax error: --token-key-type does not apply with --signing-key");
    auto output = Output::create(ctx);
    if (!output)
        return std::unexpected(output.error());
    auto keys = loadKeyFile(ctx.options.keyFile);
    if (!keys)
        return std::unexpected(keys.error());
    bool asked = false;
    auto const master = externalSigner(ctx, "master key", asked);

    if (ctx.options.signingKey)
    {
        auto const manifest = keys->createManifest(
            *ctx.options.signingKey, externalSigner(ctx, "signing key", asked), master);
        if (!manifest)
            return std::unexpected(manifest.error());
        if (auto const saved = saveKeyFile(ctx.options.keyFile, *keys); !saved)
            return std::unexpected(saved.error());
        if (auto const written = output->manifest(*manifest); !written)
            return std::unexpected(written.error());
        return EXIT_SUCCESS;
    }

    auto const keyType = ctx.options.tokenKeyType.value_or(kDefaultTokenKeyType);
    auto const token = keys->createToken(keyType, master);
    if (!token)
        return std::unexpected(token.error());
    if (auto const saved = saveKeyFile(ctx.options.keyFile, *keys); !saved)
        return std::unexpected(saved.error());
    auto const written =
        output->block("validator_token", nodePublic(*keys), tokenToBase64(*token), keyType);
    if (!written)
        return std::unexpected(written.error());
    return EXIT_SUCCESS;
}

[[nodiscard]] Expected<int>
cmdRevokeKeys(Args const&, Context const& ctx)
{
    auto output = Output::create(ctx);
    if (!output)
        return std::unexpected(output.error());
    auto keys = loadKeyFile(ctx.options.keyFile);
    if (!keys)
        return std::unexpected(keys.error());
    warnRevocation(*keys, ctx.err);
    bool asked = false;
    auto const revocation = keys->revoke(externalSigner(ctx, "master key", asked));
    if (!revocation)
        return std::unexpected(revocation.error());
    if (auto const saved = saveKeyFile(ctx.options.keyFile, *keys); !saved)
        return std::unexpected(saved.error());
    auto const written =
        output->block("validator_key_revocation", nodePublic(*keys), *revocation, std::nullopt);
    if (!written)
        return std::unexpected(written.error());
    return EXIT_SUCCESS;
}

[[nodiscard]] Expected<int>
setDomain(std::optional<std::string> const& domain, Context const& ctx)
{
    auto output = Output::create(ctx);
    if (!output)
        return std::unexpected(output.error());
    auto keys = loadUnrevoked(ctx.options.keyFile);
    if (!keys)
        return std::unexpected(keys.error());

    if (domain == keys->domain())
    {
        if (!domain)
        {
            ctx.out << "The domain name was already cleared!\n";
        }
        else
        {
            ctx.out << "The domain name was already set.\n";
        }
        return EXIT_SUCCESS;
    }

    if (auto const set = keys->setDomain(domain); !set)
        return std::unexpected(set.error());
    auto const token = keys->createToken(kDefaultTokenKeyType);
    if (!token)
        return std::unexpected(token.error());
    if (auto const saved = saveKeyFile(ctx.options.keyFile, *keys); !saved)
        return std::unexpected(saved.error());

    if (!domain)
    {
        ctx.out << "The domain name has been cleared.\n";
    }
    else
    {
        ctx.out << std::format("The domain name has been set to: {}\n\n", *domain);
    }
    if (auto const attested = emitAttestation(*keys, ctx); !attested)
        return std::unexpected(attested.error());
    ctx.out << "\n"
            << "You also need to update the xrpld.cfg file to add a new\n"
               "validator token and restart xrpld:\n\n";
    auto const written = output->block(
        "validator_token", nodePublic(*keys), tokenToBase64(*token), kDefaultTokenKeyType);
    if (!written)
        return std::unexpected(written.error());
    return EXIT_SUCCESS;
}

[[nodiscard]] Expected<int>
cmdSetDomain(Args const& args, Context const& ctx)
{
    // An empty domain is no domain.
    if (args[0].empty())
        return setDomain(std::nullopt, ctx);
    return setDomain(args[0], ctx);
}

[[nodiscard]] Expected<int>
cmdClearDomain(Args const&, Context const& ctx)
{
    return setDomain(std::nullopt, ctx);
}

[[nodiscard]] Expected<int>
cmdAttestDomain(Args const&, Context const& ctx)
{
    auto const keys = loadUnrevoked(ctx.options.keyFile);
    if (!keys)
        return std::unexpected(keys.error());
    if (auto const attested = emitAttestation(*keys, ctx); !attested)
        return std::unexpected(attested.error());
    return EXIT_SUCCESS;
}

[[nodiscard]] Expected<int>
cmdSign(Args const& args, Context const& ctx)
{
    auto const& data = args[0];
    if (data.empty())
        return runtimeError("Syntax error: Must specify data string to sign");
    auto const keys = loadKeyFile(ctx.options.keyFile);
    if (!keys)
        return std::unexpected(keys.error());
    if (keys->isRevoked())
        ctx.err << "WARNING: Validator keys have been revoked!\n\n";
    auto const signature = keys->sign(data);
    if (!signature)
        return std::unexpected(signature.error());
    ctx.out << *signature << std::endl;
    return EXIT_SUCCESS;
}

[[nodiscard]] Expected<int>
cmdShowManifest(Args const& args, Context const& ctx)
{
    // The encoding is optional; base64 is what a list's "manifest" field and
    // --manifest-file take.
    std::string encoding = "base64";
    if (!args.empty())
        encoding = args[0];
    bool const isHex = encoding == "hex";
    if (!isHex && encoding != "base64")
        return runtimeError(std::format("Unknown encoding '{}'", encoding));

    auto const keys = loadKeyFile(ctx.options.keyFile);
    if (!keys)
        return std::unexpected(keys.error());
    auto const stored = keys->storedManifest();
    if (!stored)
    {
        ctx.out << "The last manifest generated is unavailable. You can\n"
                   "generate a new one.\n\n";
        return EXIT_SUCCESS;
    }
    auto const& bytes = stored->serialized;
    ctx.out << std::format(
        "Manifest #{} ({}):\n{}\n\n",
        stored->sequence,
        isHex ? "Hex" : "Base64",
        isHex ? strHex(makeSlice(bytes)) : base64Encode(bytes));
    return EXIT_SUCCESS;
}

[[nodiscard]] Expected<void>
emitSignedList(
    Manifest const& manifest,
    UnsignedList const& list,
    std::string const& signatureHex,
    Context const& ctx,
    Output& output)
{
    std::optional<json::Value> append;
    if (ctx.options.appendFile)
    {
        auto existing = readJsonFile(*ctx.options.appendFile);
        if (!existing)
            return std::unexpected(existing.error());
        append = std::move(*existing);
    }
    auto const now = netClockNow(ctx.clock());
    if (!now)
        return std::unexpected(now.error());
    auto const document = makeSignedList(
        manifest,
        list,
        signatureHex,
        ctx.options.listVersion.value_or(kListVersion1),
        append,
        *now);
    if (!document)
        return std::unexpected(document.error());
    return output.json(*document);
}

[[nodiscard]] Expected<int>
cmdSignList(Args const& args, Context const& ctx)
{
    if (ctx.options.tokenFile.has_value() == ctx.options.manifestFile.has_value())
    {
        return usageError(
            "Syntax error: sign_list needs --token-file or --manifest-file, and not both");
    }
    auto output = Output::create(ctx, args[0], FileMode::Published);
    if (!output)
        return std::unexpected(output.error());

    if (ctx.options.tokenFile)
    {
        auto const token = loadTokenFile(*ctx.options.tokenFile);
        if (!token)
            return std::unexpected(token.error());
        auto const manifest = parseManifest(token->manifest);
        if (!manifest || !manifest->signingKey)
            return runtimeError("The token's manifest is not valid");

        auto const signingKey = *manifest->signingKey;
        if (derivePublicKey(keyTypeOf(signingKey), token->validationSecret) != signingKey)
            return runtimeError("The token's secret does not match its manifest");

        auto const list = loadUnsignedList(args[0]);
        if (!list)
            return std::unexpected(list.error());
        auto const signature =
            strHex(sign(signingKey, token->validationSecret, makeSlice(list->bytes)));
        auto const emitted = emitSignedList(*manifest, *list, signature, ctx, *output);
        if (!emitted)
            return std::unexpected(emitted.error());
        return EXIT_SUCCESS;
    }

    // The signing key is held outside the tool: its holder signs the list.
    auto const manifest = loadManifestFile(*ctx.options.manifestFile);
    if (!manifest)
        return std::unexpected(manifest.error());
    auto const& signingKey = manifest->signingKey;
    if (!signingKey)
        return runtimeError("The manifest is revoked");
    auto const list = loadUnsignedList(args[0]);
    if (!list)
        return std::unexpected(list.error());
    auto const now = netClockNow(ctx.clock());
    if (!now)
        return std::unexpected(now.error());
    if (auto const unexpired = requireUnexpired(*list, *now); !unexpired)
        return std::unexpected(unexpired.error());
    bool asked = false;
    auto const signature = askSignature(ctx, makeSlice(list->bytes), "signing key", asked);
    if (!signature)
        return std::unexpected(signature.error());
    if (!verify(*signingKey, makeSlice(list->bytes), makeSlice(*signature)))
        return runtimeError("The signature does not verify under the manifest's signing key");
    auto const emitted = emitSignedList(*manifest, *list, strHex(*signature), ctx, *output);
    if (!emitted)
        return std::unexpected(emitted.error());
    return EXIT_SUCCESS;
}

[[nodiscard]] Expected<int>
cmdVerifyList(Args const& args, Context const& ctx)
{
    std::optional<UnsignedList> roster;
    if (ctx.options.validatorsFile)
    {
        auto validators = loadUnsignedList(*ctx.options.validatorsFile);
        if (!validators)
            return std::unexpected(validators.error());
        roster = std::move(*validators);
    }

    auto const document = readJsonFile(args[0]);
    if (!document)
        return std::unexpected(document.error());
    auto const now = netClockNow(ctx.clock());
    if (!now)
        return std::unexpected(now.error());
    auto const report = verifyList(*document, roster, ctx.options.expectedKey, *now);
    ctx.out << report.toStyledString() << std::endl;
    return report["ok"].asBool() ? EXIT_SUCCESS : EXIT_FAILURE;
}

/**
 * The most options one command takes.
 */
constexpr std::size_t kMaxCommandOptions = 5;

struct Command
{
    std::string_view name;
    std::string_view synopsis;  ///< The arguments after the name, for the help.
    std::string_view help;
    std::size_t minArgs;
    std::size_t maxArgs;
    /**
     * The long names of the options the command takes; any other is refused.
     */
    std::array<std::string_view, kMaxCommandOptions> options;
    Expected<int> (*run)(Args const&, Context const&);
};

constexpr auto kCommands = std::to_array<Command>({
    {
        .name = "create_keys",
        .synopsis = "",
        .help = "Generate validator keys.",
        .minArgs = 0,
        .maxArgs = 0,
        .options = {"keyfile", "key-type", "token-sequence"},
        .run = cmdCreateKeys,
    },
    {
        .name = "create_external",
        .synopsis = "<public key>",
        .help = "Generate validator keys whose master key an external signer holds.",
        .minArgs = 1,
        .maxArgs = 1,
        .options = {"keyfile", "token-sequence"},
        .run = cmdCreateExternal,
    },
    {
        .name = "create_token",
        .synopsis = "",
        .help = "Generate validator token; with --signing-key, a manifest for that key.",
        .minArgs = 0,
        .maxArgs = 0,
        .options = {"keyfile", "token-key-type", "signing-key", "out"},
        .run = cmdCreateToken,
    },
    {
        .name = "revoke_keys",
        .synopsis = "",
        .help = "Revoke validator keys.",
        .minArgs = 0,
        .maxArgs = 0,
        .options = {"keyfile", "out"},
        .run = cmdRevokeKeys,
    },
    {
        .name = "set_domain",
        .synopsis = "<domain>",
        .help = "Associate a domain with the validator key.",
        .minArgs = 1,
        .maxArgs = 1,
        .options = {"keyfile", "out"},
        .run = cmdSetDomain,
    },
    {
        .name = "clear_domain",
        .synopsis = "",
        .help = "Disassociate a domain from a validator key.",
        .minArgs = 0,
        .maxArgs = 0,
        .options = {"keyfile", "out"},
        .run = cmdClearDomain,
    },
    {
        .name = "attest_domain",
        .synopsis = "",
        .help = "Produce the attestation string for a domain.",
        .minArgs = 0,
        .maxArgs = 0,
        .options = {"keyfile"},
        .run = cmdAttestDomain,
    },
    {
        .name = "sign",
        .synopsis = "<data>",
        .help = "Sign string with validator key.",
        .minArgs = 1,
        .maxArgs = 1,
        .options = {"keyfile"},
        .run = cmdSign,
    },
    {
        .name = "show_manifest",
        .synopsis = "[hex|base64]",
        .help = "Display the last generated manifest.",
        .minArgs = 0,
        .maxArgs = 1,
        .options = {"keyfile"},
        .run = cmdShowManifest,
    },
    {
        .name = "sign_list",
        .synopsis = "<unsigned list>",
        .help = "Sign a list with --token-file, or --manifest-file for an external signing key.",
        .minArgs = 1,
        .maxArgs = 1,
        .options = {"token-file", "manifest-file", "out", "list-version", "append"},
        .run = cmdSignList,
    },
    {
        .name = "verify_list",
        .synopsis = "<list>",
        .help = "Check a published list; --validators and --expected-key add checks.",
        .minArgs = 1,
        .maxArgs = 1,
        .options = {"validators", "expected-key"},
        .run = cmdVerifyList,
    },
});

[[nodiscard]] Expected<std::reference_wrapper<Command const>>
findCommand(std::string_view name)
{
    auto const it = std::ranges::find(kCommands, name, &Command::name);
    if (it == kCommands.end())
        return usageError(std::format("Unknown command: {}", name));
    return std::cref(*it);
}

}  // namespace

Expected<PublicKey>
parsePublicKey(std::string const& data)
{
    auto const key = [&] -> std::optional<PublicKey> {
        if (auto const base58 = parseBase58<PublicKey>(TokenType::NodePublic, data))
            return acceptedKey(base58->slice());
        if (auto const hexKey = parseHexKey(data))
            return hexKey;
        if (auto const bytes = decodeBase64Exact(data))
            return acceptedKey(makeSlice(*bytes));
        return std::nullopt;
    }();
    if (!key)
        return runtimeError(std::format("Unable to parse public key: {}", data));
    return *key;
}

Expected<std::uint32_t>
netClockNow(std::chrono::system_clock::time_point now)
{
    using namespace std::chrono;
    auto const since1970 = duration_cast<seconds>(now.time_since_epoch());
    auto const count = (since1970 - kEpochOffset).count();
    if (count < 0 || count > std::numeric_limits<std::uint32_t>::max())
        return runtimeError("The system clock is outside the range of network time");
    return unsafeCast<std::uint32_t>(count);
}

Expected<std::span<std::string_view const>>
commandOptions(std::string_view command)
{
    auto const entry = findCommand(command);
    if (!entry)
        return std::unexpected(entry.error());
    return std::span<std::string_view const>(entry->get().options);
}

void
printCommands(std::ostream& out)
{
    for (auto const& entry : kCommands)
    {
        out << std::format(
            "  {}{}{}\n      {}\n",
            entry.name,
            entry.synopsis.empty() ? "" : " ",
            entry.synopsis,
            entry.help);
    }
}

Expected<int>
runCommand(
    std::string const& command,
    std::vector<std::string> const& args,
    ToolOptions const& options,
    std::istream& in,
    std::ostream& out,
    std::ostream& err,
    Clock clock)
{
    auto const found = findCommand(command);
    if (!found)
        return std::unexpected(found.error());
    Command const& entry = *found;
    if (args.size() < entry.minArgs || args.size() > entry.maxArgs)
        return usageError("Syntax error: Wrong number of arguments");

    Context const ctx{.options = options, .in = in, .out = out, .err = err, .clock = clock};
    auto const exitCode = entry.run(args, ctx);
    if (!exitCode)
        return std::unexpected(exitCode.error());
    // A result that never reached the caller, such as a token, is a failure.
    out.flush();
    if (!out)
        return runtimeError("Cannot write the output");
    return exitCode;
}

}  // namespace xrpl::tools
