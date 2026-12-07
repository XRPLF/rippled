#include <tools/validator-keys/Commands.h>

#include <tools/validator-keys/Files.h>
#include <tools/validator-keys/ListSigning.h>
#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <boost/algorithm/string/trim.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <istream>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace xrpl::tools {

namespace {

constexpr std::size_t kBlockLineLength = 72;
constexpr std::string_view kForPublishers =
    "This token's signing key is ed25519: it is for sign_list --token-file; "
    "xrpld loads only secp256k1, falcon and sphincs validator tokens";
constexpr std::string_view kFalconConfig =
    "This token's signing key is falcon: xrpld loads it only with\n\n"
    "[validator_key_type]\nfalcon\n\n"
    "in xrpld.cfg. Use it only where the QuantumFalcon amendment is enabled: until then "
    "servers refuse a falcon key. sign_list --token-file also takes it";
constexpr std::string_view kSphincsConfig =
    "This token's signing key is sphincs: xrpld loads it only with\n\n"
    "[validator_key_type]\nsphincs\n\n"
    "in xrpld.cfg. Use it only where the QuantumSphincs amendment is enabled: until then "
    "servers refuse a sphincs key. A sphincs signature takes about half a second, and a "
    "validator signs each proposal and validation with this key. sign_list --token-file also "
    "takes it";

using Args = std::vector<std::string>;

struct Context
{
    ToolOptions const& options;
    std::istream& in;
    std::ostream& out;
    std::ostream& err;
};

// Where a command's result goes: the file named by `--out`, replaced whole
// once the command has succeeded, or the output stream. The file is prepared
// before the command changes any state so an unwritable path fails first.
class Output
{
private:
    // Unset when the result goes to the output stream.
    std::optional<TempFile> file_;
    std::ostream& out_;

public:
    // `input` is a file the command reads besides those in the options:
    // `--out` may not name any input except `--append`, whose document the
    // output replaces once it is complete.
    explicit Output(
        Context const& ctx,
        std::optional<std::filesystem::path> const& input = std::nullopt,
        FileMode mode = FileMode::OwnerOnly)
        : out_(ctx.out)
    {
        auto const& options = ctx.options;
        if (!options.outFile)
            return;

        std::vector<std::filesystem::path> read;
        read.push_back(options.keyFile);
        if (input)
            read.push_back(*input);
        for (auto const* file : {&options.tokenFile, &options.manifestFile})
        {
            if (*file)
                read.push_back(**file);
        }
        for (auto const& file : read)
        {
            std::error_code ec;
            if (std::filesystem::equivalent(file, *options.outFile, ec))
            {
                Throw<std::runtime_error>(
                    "--out names an input file: " + options.outFile->string());
            }
        }

        file_.emplace(*options.outFile, "output file", mode);
    }

    // A config block in 72-character lines; an ed25519 token is for list
    // signing, since xrpld loads only secp256k1, falcon and sphincs validator tokens.
    void
    block(
        std::string const& section,
        std::string const& publicKey,
        std::string const& body,
        std::optional<KeyType> tokenKeyType)
    {
        std::string text = "# validator public key: " + publicKey + "\n\n[" + section + "]\n";
        for (std::size_t i = 0; i < body.size(); i += kBlockLineLength)
            text.append(body, i, kBlockLineLength).push_back('\n');

        bool const forPublishers = tokenKeyType == KeyType::Ed25519;
        // The [validator_key_type] note of a post-quantum token, or empty.
        std::string_view const typeNote = tokenKeyType == KeyType::Falcon ? kFalconConfig
            : tokenKeyType == KeyType::Sphincs                            ? kSphincsConfig
                                                                          : std::string_view{};
        if (!file_)
        {
            if (forPublishers)
            {
                out_ << kForPublishers << ":\n\n";
            }
            else
            {
                out_ << "Update xrpld.cfg file with these values and restart xrpld:\n\n";
            }
            out_ << text << std::endl;
            if (!typeNote.empty())
                out_ << typeNote << "\n";
            return;
        }
        write(*file_, text, "[" + section + "]");
        if (forPublishers)
            out_ << kForPublishers << "\n";
        if (!typeNote.empty())
            out_ << typeNote << "\n";
    }

    // A base64 manifest alone: the file a list publisher names with --manifest-file.
    void
    manifest(std::string const& base64)
    {
        if (!file_)
        {
            out_ << "The manifest for a validator-list publisher; save it and pass it to\n"
                    "sign_list with --manifest-file:\n\n"
                 << base64 << std::endl;
            return;
        }
        write(*file_, base64 + "\n", "The manifest");
    }

    void
    json(json::Value const& jv)
    {
        auto const text = jv.toStyledString();
        // verify_list and --append read at most this much.
        if (text.size() > kMaxFileBytes)
        {
            Throw<std::runtime_error>(
                "The signed list is larger than " + std::to_string(kMaxFileBytes) + " bytes");
        }
        if (!file_)
        {
            out_ << text << std::endl;
            return;
        }
        write(*file_, text, "The list");
    }

private:
    void
    write(TempFile& file, std::string const& text, std::string const& what)
    {
        file.write(text);
        file.commit();
        out_ << what << " written to " << file.target().string() << "\n";
    }
};

// Decodes a signature given as hex or base64. Only using it shows whether it
// is right, so any string that decodes is accepted.
[[nodiscard]] Blob
decodeSignature(std::string const& data)
{
    if (auto const bytes = strUnHex(data))
        return *bytes;
    if (auto const bytes = decodeBase64Exact(data))
        return Blob(bytes->begin(), bytes->end());
    Throw<std::runtime_error>("Invalid signature encoding");
}

[[nodiscard]] json::Value
readJsonFile(std::filesystem::path const& file)
{
    json::Value jv;
    if (!json::Reader().parse(readFile(file), jv))
        Throw<std::runtime_error>("Not a JSON document: " + file.string());
    return jv;
}

[[nodiscard]] std::string
nodePublic(SigningKeys const& keys)
{
    return toBase58(TokenType::NodePublic, keys.publicKey());
}

// The signing key type of a token when --token-key-type is not given: falcon
// under a falcon master key and sphincs under a sphincs one, so a post-quantum
// validator keeps its type, and secp256k1 under another.
[[nodiscard]] KeyType
defaultTokenKeyType(SigningKeys const& keys)
{
    auto const type = publicKeyType(keys.publicKey());
    return type == KeyType::Falcon || type == KeyType::Sphincs ? *type : KeyType::Secp256k1;
}

void
storedNotice(std::filesystem::path const& keyFile, std::ostream& out)
{
    out << "Validator keys stored in " << keyFile.string()
        << "\n\nThis file should be stored securely and not shared.\n\n";
}

SigningKeys
loadUnrevoked(std::filesystem::path const& keyFile)
{
    auto const keys = loadKeyFile(keyFile);
    if (keys.isRevoked())
        Throw<std::runtime_error>("Operation error: The specified master key has been revoked!");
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

// Gets a signature from whoever holds a key outside the key file. The bytes
// to sign go to stdout as one hex line, the first time one of a command's
// signatures is asked for; each signature is one line of stdin.
[[nodiscard]] Blob
askSignature(Context const& ctx, Slice bytes, std::string_view holder, bool& asked)
{
    if (!std::exchange(asked, true))
        ctx.out << strHex(bytes) << std::endl;
    ctx.err << "Sign the bytes above with the " << holder
            << " and enter the signature, as hex or base64:" << std::endl;
    std::string line;
    std::getline(ctx.in, line);
    boost::algorithm::trim(line);
    if (line.empty())
        Throw<std::runtime_error>("No signature given");
    return decodeSignature(line);
}

// A signer that asks for the signature of @p holder.
[[nodiscard]] Signer
externalSigner(Context const& ctx, std::string_view holder, bool& asked)
{
    return [&ctx, holder, &asked](Slice bytes) { return askSignature(ctx, bytes, holder, asked); };
}

void
emitAttestation(SigningKeys const& keys, Context const& ctx)
{
    if (keys.domain().empty())
    {
        ctx.out << "No attestation is necessary if no domain is specified!\n"
                   "If you have an attestation in your xrp-ledger.toml\n"
                   "you should remove it at this time.\n";
        return;
    }
    ctx.out << "The domain attestation for validator " << nodePublic(keys) << " is:\n\n"
            << "attestation=\"" << keys.sign(keys.attestationData()) << "\"\n\n"
            << "You should include it in your xrp-ledger.toml file in the\n"
               "section for this validator.\n";
}

int
cmdCreateKeys(Args const&, Context const& ctx)
{
    SigningKeys const keys(
        ctx.options.keyType.value_or(KeyType::Ed25519), ctx.options.tokenSequence.value_or(0));
    createKeyFile(ctx.options.keyFile, keys);
    storedNotice(ctx.options.keyFile, ctx.out);
    return EXIT_SUCCESS;
}

int
cmdCreateExternal(Args const& args, Context const& ctx)
{
    SigningKeys const keys(parsePublicKey(args[0]), ctx.options.tokenSequence.value_or(0));
    createKeyFile(ctx.options.keyFile, keys);
    storedNotice(ctx.options.keyFile, ctx.out);
    return EXIT_SUCCESS;
}

int
cmdCreateToken(Args const&, Context const& ctx)
{
    if (ctx.options.signingKey && ctx.options.tokenKeyType)
        Throw<UsageError>("Syntax error: --token-key-type does not apply with --signing-key");
    Output output(ctx);
    auto keys = loadKeyFile(ctx.options.keyFile);
    bool asked = false;
    auto const master = externalSigner(ctx, "master key", asked);

    if (ctx.options.signingKey)
    {
        auto const manifest = keys.createManifest(
            *ctx.options.signingKey, externalSigner(ctx, "signing key", asked), master);
        saveKeyFile(ctx.options.keyFile, keys);
        output.manifest(manifest);
        return EXIT_SUCCESS;
    }

    auto const keyType = ctx.options.tokenKeyType.value_or(defaultTokenKeyType(keys));
    auto const token = keys.createToken(keyType, master);
    saveKeyFile(ctx.options.keyFile, keys);
    output.block("validator_token", nodePublic(keys), tokenToBase64(token), keyType);
    return EXIT_SUCCESS;
}

int
cmdRevokeKeys(Args const&, Context const& ctx)
{
    Output output(ctx);
    auto keys = loadKeyFile(ctx.options.keyFile);
    warnRevocation(keys, ctx.err);
    bool asked = false;
    auto const revocation = keys.revoke(externalSigner(ctx, "master key", asked));
    saveKeyFile(ctx.options.keyFile, keys);
    output.block("validator_key_revocation", nodePublic(keys), revocation, std::nullopt);
    return EXIT_SUCCESS;
}

int
setDomain(std::string const& domain, Context const& ctx)
{
    Output output(ctx);
    auto keys = loadUnrevoked(ctx.options.keyFile);

    if (domain == keys.domain())
    {
        if (domain.empty())
        {
            ctx.out << "The domain name was already cleared!\n";
        }
        else
        {
            ctx.out << "The domain name was already set.\n";
        }
        return EXIT_SUCCESS;
    }

    keys.setDomain(domain);
    auto const keyType = defaultTokenKeyType(keys);
    auto const token = keys.createToken(keyType);
    saveKeyFile(ctx.options.keyFile, keys);

    if (domain.empty())
    {
        ctx.out << "The domain name has been cleared.\n";
    }
    else
    {
        ctx.out << "The domain name has been set to: " << domain << "\n\n";
    }
    emitAttestation(keys, ctx);
    ctx.out << "\n"
            << "You also need to update the xrpld.cfg file to add a new\n"
               "validator token and restart xrpld:\n\n";
    output.block("validator_token", nodePublic(keys), tokenToBase64(token), keyType);
    return EXIT_SUCCESS;
}

int
cmdSetDomain(Args const& args, Context const& ctx)
{
    return setDomain(args[0], ctx);
}

int
cmdClearDomain(Args const&, Context const& ctx)
{
    return setDomain("", ctx);
}

int
cmdAttestDomain(Args const&, Context const& ctx)
{
    emitAttestation(loadUnrevoked(ctx.options.keyFile), ctx);
    return EXIT_SUCCESS;
}

int
cmdSign(Args const& args, Context const& ctx)
{
    auto const& data = args[0];
    if (data.empty())
        Throw<std::runtime_error>("Syntax error: Must specify data string to sign");
    auto const keys = loadKeyFile(ctx.options.keyFile);
    if (keys.isRevoked())
        ctx.err << "WARNING: Validator keys have been revoked!\n\n";
    ctx.out << keys.sign(data) << std::endl;
    return EXIT_SUCCESS;
}

int
cmdShowManifest(Args const& args, Context const& ctx)
{
    // The encoding is optional; base64 is what a list's "manifest" field and
    // --manifest-file take.
    std::string encoding = "base64";
    if (!args.empty())
        encoding = args[0];
    bool const hex = encoding == "hex";
    if (!hex && encoding != "base64")
        Throw<std::runtime_error>("Unknown encoding '" + encoding + "'");

    auto const keys = loadKeyFile(ctx.options.keyFile);
    auto const& m = keys.manifest();
    auto const stored = deserializeManifest(m);
    if (!stored)
    {
        ctx.out << "The last manifest generated is unavailable. You can\n"
                   "generate a new one.\n\n";
        return EXIT_SUCCESS;
    }
    ctx.out << "Manifest #" << stored->sequence;
    if (hex)
    {
        ctx.out << " (Hex):\n" << strHex(makeSlice(m));
    }
    else
    {
        ctx.out << " (Base64):\n" << base64Encode(m.data(), m.size());
    }
    ctx.out << "\n\n";
    return EXIT_SUCCESS;
}

// The key a manifest delegates to.
[[nodiscard]] PublicKey
signingKeyOf(Manifest const& manifest)
{
    if (!manifest.signingKey)
        Throw<std::runtime_error>("The manifest is revoked");
    return *manifest.signingKey;
}

void
emitSignedList(
    Manifest const& manifest,
    UnsignedList const& list,
    std::string const& signatureHex,
    Context const& ctx,
    Output& output)
{
    std::optional<json::Value> append;
    if (ctx.options.appendFile)
        append = readJsonFile(*ctx.options.appendFile);
    output.json(makeSignedList(
        manifest, list, signatureHex, ctx.options.listVersion.value_or(1), append, netClockNow()));
}

int
cmdSignList(Args const& args, Context const& ctx)
{
    if (ctx.options.tokenFile.has_value() == ctx.options.manifestFile.has_value())
    {
        Throw<UsageError>(
            "Syntax error: sign_list needs --token-file or --manifest-file, and not both");
    }
    Output output(ctx, args[0], FileMode::Published);

    if (ctx.options.tokenFile)
    {
        auto const token = loadTokenFile(*ctx.options.tokenFile);
        auto const manifest = parseManifest(token.manifest);
        if (!manifest || !manifest->signingKey)
            Throw<std::runtime_error>("The token's manifest is not valid");

        auto const signingKey = *manifest->signingKey;
        // Every PublicKey has a type, so value_or never falls back. A secret
        // of another type's size derives no key.
        if (tryDerivePublicKey(
                publicKeyType(signingKey).value_or(KeyType::Secp256k1), token.validationSecret) !=
            signingKey)
            Throw<std::runtime_error>("The token's secret does not match its manifest");

        auto const list = loadUnsignedList(args[0]);
        auto const signature =
            strHex(sign(signingKey, token.validationSecret, makeSlice(list.bytes)));
        emitSignedList(*manifest, list, signature, ctx, output);
        return EXIT_SUCCESS;
    }

    // The signing key is held outside the tool: its holder signs the list.
    auto const manifest = loadManifestFile(*ctx.options.manifestFile);
    auto const signingKey = signingKeyOf(manifest);
    auto const list = loadUnsignedList(args[0]);
    requireUnexpired(list, netClockNow());
    bool asked = false;
    auto const sig = askSignature(ctx, makeSlice(list.bytes), "signing key", asked);
    if (!verify(signingKey, makeSlice(list.bytes), makeSlice(sig)))
        Throw<std::runtime_error>("The signature does not verify under the manifest's signing key");
    emitSignedList(manifest, list, strHex(sig), ctx, output);
    return EXIT_SUCCESS;
}

int
cmdVerifyList(Args const& args, Context const& ctx)
{
    std::optional<UnsignedList> roster;
    if (ctx.options.validatorsFile)
        roster = loadUnsignedList(*ctx.options.validatorsFile);

    auto const report =
        verifyList(readJsonFile(args[0]), roster, ctx.options.expectedKey, netClockNow());
    ctx.out << report.toStyledString() << std::endl;
    return report["ok"].asBool() ? EXIT_SUCCESS : EXIT_FAILURE;
}

struct Command
{
    std::string_view name;
    // The arguments after the name, for the help.
    std::string_view synopsis;
    std::string_view help;
    std::size_t minArgs;
    std::size_t maxArgs;
    // The long names of the options the command takes; any other is refused.
    std::array<std::string_view, 5> options;
    int (*run)(Args const&, Context const&);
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

[[nodiscard]] Command const&
findCommand(std::string_view name)
{
    auto const it = std::ranges::find(kCommands, name, &Command::name);
    if (it == kCommands.end())
        Throw<UsageError>("Unknown command: " + std::string(name));
    return *it;
}

}  // namespace

PublicKey
parsePublicKey(std::string const& data)
{
    if (auto const key = parseBase58<PublicKey>(TokenType::NodePublic, data))
        return *key;
    if (auto const key = parseHexKey(data))
        return *key;
    if (auto const bytes = decodeBase64Exact(data); bytes && publicKeyType(makeSlice(*bytes)))
        return PublicKey(makeSlice(*bytes));
    Throw<std::runtime_error>("Unable to parse public key: " + data);
}

bool
takesOption(std::string_view command, std::string_view option)
{
    return std::ranges::contains(findCommand(command).options, option);
}

void
printCommands(std::ostream& out)
{
    for (auto const& c : kCommands)
    {
        std::string usage(c.name);
        if (!c.synopsis.empty())
            usage.append(" ").append(c.synopsis);
        out << "  " << usage << "\n      " << c.help << "\n";
    }
}

int
runCommand(
    std::string const& command,
    std::vector<std::string> const& args,
    ToolOptions const& options,
    std::istream& in,
    std::ostream& out,
    std::ostream& err)
{
    auto const& c = findCommand(command);
    if (args.size() < c.minArgs || args.size() > c.maxArgs)
        Throw<UsageError>("Syntax error: Wrong number of arguments");

    Context const ctx{.options = options, .in = in, .out = out, .err = err};
    int const rc = c.run(args, ctx);
    // A result that never reached the caller, such as a token, is a failure.
    out.flush();
    if (!out)
        Throw<std::runtime_error>("Cannot write the output");
    return rc;
}

}  // namespace xrpl::tools
