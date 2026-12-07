#include <tools/validator-keys/Commands.h>

#include <tools/validator-keys/Files.h>
#include <tools/validator-keys/ListSigning.h>
#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/Secret.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <gtest/gtest.h>
#include <sys/resource.h>
#include <sys/wait.h>

#ifdef __APPLE__
#include <crt_externs.h>
#endif
#include <sys/types.h>

#include <Fixtures.h>
#include <fcntl.h>
#include <spawn.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <ios>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::tools::test {

namespace {

constexpr std::string_view kArgError = "Syntax error: Wrong number of arguments";
constexpr std::string_view kRevokedOperation =
    "Operation error: The specified master key has been revoked!";
constexpr std::string_view kExhausted =
    "Maximum number of tokens have already been generated.\n"
    "Revoke validator keys if previous token has been compromised.";
constexpr std::string_view kForPublishers =
    "This token's signing key is ed25519: it is for sign_list --token-file; "
    "xrpld loads only secp256k1, falcon and sphincs validator tokens";
constexpr std::string_view kFalconConfig =
    "This token's signing key is falcon: xrpld loads it only with\n\n"
    "[validator_key_type]\nfalcon\n\n"
    "in xrpld.cfg.";
// The sizes of a Falcon-512 key and of its padded signature.
constexpr std::size_t kFalconPublicKeySize = 897;
constexpr std::size_t kFalconSecretKeySize = 1281;
constexpr std::size_t kFalconSignatureSize = 666;
constexpr std::string_view kSphincsConfig =
    "This token's signing key is sphincs: xrpld loads it only with\n\n"
    "[validator_key_type]\nsphincs\n\n"
    "in xrpld.cfg.";
// The sizes of a SLH-DSA-SHA2-128s key, secret and signature, and of the
// largest SLH-DSA manifest a server accepts (both keys SLH-DSA, no domain:
// 4 + 5 + 35 + 35 + 7859 + 7860 + 130 less the 4-byte sfVersion and the
// 130-byte domain allowance).
constexpr std::size_t kSphincsPublicKeySize = 33;
constexpr std::size_t kSphincsSecretKeySize = 64;
constexpr std::size_t kSphincsSignatureSize = 7856;
constexpr std::size_t kMaxSphincsManifestBytes = 15928;
constexpr std::string_view kUpdateConfig = "Update xrpld.cfg";
constexpr std::string_view kAlsoUpdateConfig = "You also need to update the xrpld.cfg file";

struct CommandsTest : ::testing::Test
{
    TempDir dir;
    ToolOptions options = optionsFor(dir.file("validator_keys.json"));

    [[nodiscard]] std::filesystem::path
    file(std::string const& name) const
    {
        return dir.file(name);
    }

    [[nodiscard]] static std::string
    commandError(
        std::string const& command,
        std::vector<std::string> const& args,
        ToolOptions const& opts,
        std::vector<Answer> const& answers = {})
    {
        return errorOf([&] { run(command, args, opts, answers); });
    }

    [[nodiscard]] static SigningKeys
    keys(ToolOptions const& opts)
    {
        return loadKeyFile(opts.keyFile);
    }

    // The base64 inside a [validator_token] or [validator_key_revocation] block.
    static std::string
    blockBody(std::string const& text, std::string const& section)
    {
        auto const pos = text.find("[" + section + "]\n");
        if (pos == std::string::npos)
        {
            ADD_FAILURE() << "no [" << section << "] block in: " << text;
            return {};
        }
        std::string body;
        for (auto rest = text.substr(pos + section.size() + 3); !rest.empty();)
        {
            auto const eol = rest.find('\n');
            auto const line = rest.substr(0, eol);
            if (line.empty())
                break;
            body += line;
            rest = eol == std::string::npos ? "" : rest.substr(eol + 1);
        }
        return body;
    }
};

// The environment the spawned tool inherits.
char**
inheritedEnvironment()
{
#ifdef __APPLE__
    return *_NSGetEnviron();
#else
    return environ;
#endif
}

// Runs the built validator-keys binary with @p args, its stdout and stderr
// written to files in @p dir, in @p environment when given, else in this
// process's environment. With @p answers the binary's stdin and stdout are
// pipes: the first line it prints is the bytes to sign, and each answer is
// one line of its stdin. Without them its stdin is empty.
Run
runBinary(
    TempDir const& dir,
    std::vector<std::string> const& args,
    std::optional<std::vector<std::string>> environment = std::nullopt,
    std::vector<Answer> const& answers = {})
{
    std::string const outFile = dir.file("cli-stdout.txt");
    std::string const errFile = dir.file("cli-stderr.txt");
    std::string const binary = VALIDATOR_KEYS_BINARY;
    std::vector<std::string> strings{binary};
    strings.insert(strings.end(), args.begin(), args.end());
    std::vector<char*> argv;
    argv.reserve(strings.size() + 1);
    for (auto& str : strings)
        argv.push_back(str.data());
    argv.push_back(nullptr);
    std::vector<std::string> envStrings = environment.value_or(std::vector<std::string>());
    std::vector<char*> envp;
    envp.reserve(envStrings.size() + 1);
    for (auto& str : envStrings)
        envp.push_back(str.data());
    envp.push_back(nullptr);

    posix_spawn_file_actions_t actions{};
    if (::posix_spawn_file_actions_init(&actions) != 0)
        throw std::runtime_error("posix_spawn_file_actions_init failed");
    std::array<int, 2> toTool{-1, -1};
    std::array<int, 2> fromTool{-1, -1};
    if (answers.empty())
    {
        ::posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        ::posix_spawn_file_actions_addopen(
            &actions, STDOUT_FILENO, outFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    }
    else
    {
        if (::pipe(toTool.data()) != 0 || ::pipe(fromTool.data()) != 0)
            throw std::runtime_error("pipe failed");
        ::posix_spawn_file_actions_adddup2(&actions, toTool[0], STDIN_FILENO);
        ::posix_spawn_file_actions_adddup2(&actions, fromTool[1], STDOUT_FILENO);
        for (int const fd : {toTool[0], toTool[1], fromTool[0], fromTool[1]})
            ::posix_spawn_file_actions_addclose(&actions, fd);
    }
    ::posix_spawn_file_actions_addopen(
        &actions, STDERR_FILENO, errFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    pid_t pid = 0;
    int const spawned = ::posix_spawn(
        &pid,
        binary.c_str(),
        &actions,
        nullptr,
        argv.data(),
        environment ? envp.data() : inheritedEnvironment());
    ::posix_spawn_file_actions_destroy(&actions);
    if (spawned != 0)
        throw std::runtime_error("cannot spawn " + binary);

    std::string piped;
    if (!answers.empty())
    {
        ::close(toTool[0]);
        ::close(fromTool[1]);
        // Reads the tool's stdout up to a line end, or to its end.
        auto const readLine = [&] {
            char c = 0;
            while (::read(fromTool[0], &c, 1) == 1)
            {
                piped += c;
                if (c == '\n')
                    return;
            }
        };
        readLine();
        // A tool that printed no bytes line reads no signature: it has
        // refused, and a write to it could find the pipe closed.
        auto const bytes = piped.substr(0, piped.find('\n'));
        for (auto const& answer : answers)
        {
            if (bytes.empty())
                break;
            auto const line = answer(bytes) + "\n";
            std::ignore = ::write(toTool[1], line.data(), line.size());
        }
        ::close(toTool[1]);
        while (!piped.empty() && piped.size() < kMaxFileBytes)
        {
            auto const before = piped.size();
            readLine();
            if (piped.size() == before)
                break;
        }
        ::close(fromTool[0]);
    }

    int status = 0;
    if (::waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
        throw std::runtime_error(binary + " did not exit normally");
    return {
        .rc = WEXITSTATUS(status),
        .out = answers.empty() ? readFile(outFile) : piped,
        .err = readFile(errFile),
    };
}

}  // namespace

TEST_F(CommandsTest, dispatch)
{
    EXPECT_EQ(commandError("unknown", {}, options), "Unknown command: unknown");
    EXPECT_EQ(commandError("create_keys", {"x"}, options), kArgError);
    EXPECT_EQ(commandError("sign_list", {}, options), kArgError);
    EXPECT_EQ(commandError("sign_list", {"a", "b"}, options), kArgError);
}

TEST_F(CommandsTest, parse_public_key)
{
    SigningKeys const external(KeyType::Ed25519);
    auto const& key = external.publicKey();
    EXPECT_EQ(parsePublicKey(toBase58(TokenType::NodePublic, key)), key);
    EXPECT_EQ(parsePublicKey(strHex(key)), key);
    EXPECT_EQ(parsePublicKey(base64Encode(key.data(), key.size())), key);
    EXPECT_EQ(
        errorOf([] { std::ignore = parsePublicKey("abcd"); }), "Unable to parse public key: abcd");
}

TEST_F(CommandsTest, create_keys)
{
    auto const r = run("create_keys", {}, options);
    EXPECT_EQ(r.rc, EXIT_SUCCESS);
    EXPECT_NE(
        r.out.find("Validator keys stored in " + options.keyFile.string()), std::string::npos);
    EXPECT_NE(keys(options).toJson()["secret_key"].asString(), "external");
    EXPECT_EQ(
        commandError("create_keys", {}, options),
        "Refusing to overwrite existing key file: " + options.keyFile.string());
}

TEST_F(CommandsTest, create_external)
{
    SigningKeys const external(KeyType::Ed25519);
    auto const& key = external.publicKey();
    for (auto const& encoded :
         {toBase58(TokenType::NodePublic, key), strHex(key), base64Encode(key.data(), key.size())})
    {
        ToolOptions const opts =
            optionsFor(file("external-" + std::to_string(encoded.size()) + ".json"));
        EXPECT_EQ(run("create_external", {encoded}, opts).rc, EXIT_SUCCESS);
        auto const loaded = keys(opts);
        EXPECT_EQ(loaded.toJson()["secret_key"].asString(), "external");
        EXPECT_EQ(loaded.publicKey(), key);
    }

    // A secp256k1 master key is written with its own key type
    SigningKeys const secp(KeyType::Secp256k1);
    ToolOptions const secpOpts = optionsFor(file("external-secp256k1.json"));
    EXPECT_EQ(
        run("create_external", {toBase58(TokenType::NodePublic, secp.publicKey())}, secpOpts).rc,
        EXIT_SUCCESS);
    json::Value written;
    ASSERT_TRUE(json::Reader().parse(readFile(secpOpts.keyFile), written));
    EXPECT_EQ(written["key_type"].asString(), "secp256k1");
    auto const loadedSecp = keys(secpOpts);
    EXPECT_EQ(loadedSecp.toJson()["secret_key"].asString(), "external");
    EXPECT_EQ(loadedSecp.publicKey(), secp.publicKey());
    EXPECT_EQ(publicKeyType(loadedSecp.publicKey()), KeyType::Secp256k1);
    EXPECT_EQ(
        commandError("create_external", {"abcd"}, options), "Unable to parse public key: abcd");
    auto badHex = strHex(key);
    badHex.insert(badHex.size() / 2, "n");
    EXPECT_EQ(
        commandError("create_external", {badHex}, options),
        "Unable to parse public key: " + badHex);
    auto const trailing = base64Encode(key.data(), key.size()) + "!";
    EXPECT_EQ(
        commandError("create_external", {trailing}, options),
        "Unable to parse public key: " + trailing);
    run("create_external", {strHex(key)}, options);
    EXPECT_EQ(
        commandError("create_external", {strHex(key)}, options),
        "Refusing to overwrite existing key file: " + options.keyFile.string());
}

TEST_F(CommandsTest, create_token)
{
    EXPECT_EQ(
        commandError("create_token", {}, options),
        "Failed to open file: " + options.keyFile.string() + ": " +
            std::generic_category().message(ENOENT));
    // A missing directory is reported as the missing key file, not as a lock failure
    auto const inMissingDir = file("missing") / "k.json";
    EXPECT_EQ(
        commandError("create_token", {}, optionsFor(inMissingDir)),
        "Failed to open file: " + inMissingDir.string() + ": " +
            std::generic_category().message(ENOENT));
    run("create_keys", {}, options);

    auto const r = run("create_token", {}, options);
    EXPECT_EQ(r.rc, EXIT_SUCCESS);
    auto const token = required(loadValidatorToken({blockBody(r.out, "validator_token")}));
    auto const m = required(deserializeManifest(base64Decode(token.manifest)));
    EXPECT_EQ(m.sequence, 1u);
    EXPECT_EQ(required(m.signingKey), derivePublicKey(KeyType::Secp256k1, token.validationSecret));

    // Written to a file readable by the owner only, as an ed25519 token
    ToolOptions toFile = options;
    toFile.tokenKeyType = KeyType::Ed25519;
    toFile.outFile = file("token.txt");
    EXPECT_NE(run("create_token", {}, toFile).out.find("written to"), std::string::npos);
    auto const written = loadTokenFile(*toFile.outFile);
    auto const writtenManifest = required(deserializeManifest(base64Decode(written.manifest)));
    EXPECT_EQ(
        required(writtenManifest.signingKey),
        derivePublicKey(KeyType::Ed25519, written.validationSecret));
    EXPECT_EQ(
        std::filesystem::status(*toFile.outFile).permissions() &
            (std::filesystem::perms::group_all | std::filesystem::perms::others_all),
        std::filesystem::perms::none);
    EXPECT_EQ(keys(options).sequence(), 2u);

    // A symlink is not written through
    ToolOptions linked = options;
    linked.outFile = file("link.txt");
    std::filesystem::create_symlink(file("elsewhere.txt"), *linked.outFile);
    EXPECT_EQ(
        commandError("create_token", {}, linked),
        "Refusing to write through a symlink: " + linked.outFile->string());
    EXPECT_EQ(keys(options).sequence(), 2u);

    // An unwritable output path fails before the sequence is consumed
    ToolOptions unwritable = options;
    unwritable.outFile = file("missing/token.txt");
    EXPECT_EQ(
        commandError("create_token", {}, unwritable),
        "Cannot write output file: " + unwritable.outFile->string() + ": " +
            std::generic_category().message(ENOENT));
    EXPECT_EQ(keys(options).sequence(), 2u);

    // The output may not replace the key file
    ToolOptions aliased = options;
    aliased.outFile = options.keyFile;
    EXPECT_EQ(
        commandError("create_token", {}, aliased),
        "--out names an input file: " + options.keyFile.string());
    EXPECT_EQ(keys(options).sequence(), 2u);

    {
        auto const kp = generateKeyPair(KeyType::Ed25519, randomSeed());
        saveKeyFile(
            options.keyFile,
            SigningKeys(
                KeyType::Ed25519, kp.second, std::numeric_limits<std::uint32_t>::max() - 1));
        EXPECT_EQ(commandError("create_token", {}, options), kExhausted);
    }
    run("revoke_keys", {}, options);
    EXPECT_EQ(commandError("create_token", {}, options), "Validator keys have been revoked.");
}

TEST_F(CommandsTest, external_token)
{
    // The holder stands in for the hardware holding the master key
    SigningKeys const holder(KeyType::Ed25519);
    run("create_external", {toBase58(TokenType::NodePublic, holder.publicKey())}, options);
    std::string const askMaster =
        "Sign the bytes above with the master key and enter the signature, as hex or base64:\n";
    std::string const askSigning =
        "Sign the bytes above with the signing key and enter the signature, as hex or base64:\n";
    // The first line a command printed: the bytes it asked a signature for
    auto const tokenOf = [](auto const& r) {
        return required(loadValidatorToken({blockBody(r.out, "validator_token")}));
    };

    // The command prints the bytes, asks on stderr and reads the signature,
    // as hex or as base64, with any line end
    auto const hex = run("create_token", {}, options, {signedBy(holder)});
    EXPECT_EQ(hex.rc, EXIT_SUCCESS);
    EXPECT_EQ(hex.err, askMaster);
    EXPECT_EQ(required(deserializeManifest(base64Decode(tokenOf(hex).manifest))).sequence, 1u);
    auto const base64 =
        run("create_token",
            {},
            options,
            {
                [&](std::string const& bytes) {
                    auto const sig = required(strUnHex(signHex(holder, bytes)));
                    return "  " + base64Encode(sig.data(), sig.size()) + "\r";
                },
            });
    EXPECT_EQ(required(deserializeManifest(base64Decode(tokenOf(base64).manifest))).sequence, 2u);

    // No signature, one that does not decode and one over other bytes make
    // no token and leave the key file as it was
    auto const before = readFile(options.keyFile);
    EXPECT_EQ(commandError("create_token", {}, options), "No signature given");
    EXPECT_EQ(
        commandError(
            "create_token", {}, options, {[](std::string const&) { return "bad signature"; }}),
        "Invalid signature encoding");
    EXPECT_EQ(
        commandError(
            "create_token", {}, options, {[&](std::string const&) { return holder.sign("foo"); }}),
        "Manifest is not properly signed");
    EXPECT_EQ(readFile(options.keyFile), before);

    // A signing key held outside too: the bytes once, the master's signature
    // first, and a manifest without a secret, printed as base64 for a list
    // publisher's --manifest-file
    SigningKeys const signingKey(KeyType::Ed25519);
    ToolOptions withSigningKey = options;
    withSigningKey.signingKey = signingKey.publicKey();
    auto const both =
        run("create_token", {}, withSigningKey, {signedBy(holder), signedBy(signingKey)});
    EXPECT_EQ(both.rc, EXIT_SUCCESS);
    EXPECT_EQ(both.err, askMaster + askSigning);
    EXPECT_NE(both.out.find("--manifest-file"), std::string::npos);
    EXPECT_EQ(both.out.find('['), std::string::npos);
    {
        auto const lastLine = both.out.substr(both.out.rfind('\n', both.out.size() - 2) + 1);
        auto const printed =
            required(deserializeManifest(base64Decode(lastLine.substr(0, lastLine.find('\n')))));
        EXPECT_EQ(required(printed.signingKey), signingKey.publicKey());
        EXPECT_EQ(printed.sequence, 3u);
    }

    // The two signatures in each other's place, the current manifest's
    // signing key, and a key type for a key the tool does not make
    SigningKeys const signingKey2(KeyType::Ed25519);
    EXPECT_EQ(
        commandError("create_token", {}, withSigningKey, {signedBy(holder), signedBy(signingKey)}),
        "The signing key is the current manifest's; a server rejects a manifest that reuses it");
    withSigningKey.signingKey = signingKey2.publicKey();
    EXPECT_EQ(
        commandError("create_token", {}, withSigningKey, {signedBy(signingKey2), signedBy(holder)}),
        "Manifest is not properly signed");
    ToolOptions typed = withSigningKey;
    typed.tokenKeyType = KeyType::Ed25519;
    EXPECT_EQ(
        commandError("create_token", {}, typed),
        "Syntax error: --token-key-type does not apply with --signing-key");

    // With --out the manifest goes to the file as the base64 alone, and a
    // refused signature leaves no file
    ToolOptions manifestOut = withSigningKey;
    manifestOut.outFile = file("manifest.txt");
    EXPECT_EQ(
        commandError("create_token", {}, manifestOut, {signedBy(holder), signedBy(holder)}),
        "Manifest is not properly signed");
    EXPECT_FALSE(std::filesystem::exists(*manifestOut.outFile));
    EXPECT_NE(
        run("create_token", {}, manifestOut, {signedBy(holder), signedBy(signingKey2)})
            .out.find("The manifest written to"),
        std::string::npos);
    auto const manifest = loadManifestFile(*manifestOut.outFile);
    EXPECT_EQ(required(manifest.signingKey), signingKey2.publicKey());
    EXPECT_EQ(manifest.sequence, 4u);
    EXPECT_EQ(readFile(*manifestOut.outFile), base64Encode(manifest.serialized) + "\n");

    // A master key in the key file signs for itself: only the signing key's
    // signature is asked for
    ToolOptions own = optionsFor(file("own.json"));
    run("create_keys", {}, own);
    own.signingKey = signingKey.publicKey();
    EXPECT_EQ(run("create_token", {}, own, {signedBy(signingKey)}).err, askSigning);

    // set_domain and attest_domain need the master secret
    EXPECT_EQ(run("attest_domain", {}, options).out.find("No attestation is necessary"), 0u);
    EXPECT_EQ(
        commandError("set_domain", {"validator.example.com"}, options),
        "This key file cannot be used to sign.");
    EXPECT_EQ(keys(options).domain(), "");

    // Revocation
    EXPECT_EQ(
        commandError(
            "revoke_keys", {}, options, {[&](std::string const&) { return holder.sign("foo"); }}),
        "Manifest is not properly signed");
    EXPECT_FALSE(keys(options).isRevoked());
    ToolOptions toFile = options;
    toFile.outFile = file("revocation.txt");
    EXPECT_EQ(commandError("revoke_keys", {}, toFile), "No signature given");
    EXPECT_FALSE(std::filesystem::exists(*toFile.outFile));
    auto const revoked = run("revoke_keys", {}, toFile, {signedBy(holder)});
    EXPECT_NE(revoked.err.find("This will revoke"), std::string::npos);
    EXPECT_NE(revoked.out.find("written to"), std::string::npos);
    EXPECT_NE(readFile(*toFile.outFile).find("[validator_key_revocation]"), std::string::npos);
    EXPECT_TRUE(keys(options).isRevoked());
    EXPECT_NE(
        run("revoke_keys", {}, options, {signedBy(holder)}).err.find("already been revoked"),
        std::string::npos);
    EXPECT_EQ(
        commandError("create_token", {}, options, {signedBy(holder)}),
        "Validator keys have been revoked.");
}

TEST_F(CommandsTest, output_failure)
{
    run("create_keys", {}, options);
    std::ostringstream out;
    out.setstate(std::ios::badbit);
    std::ostringstream err;
    std::istringstream in;
    EXPECT_EQ(
        errorOf([&] { runCommand("create_token", {}, options, in, out, err); }),
        "Cannot write the output");
}

TEST_F(CommandsTest, out_prepared_before_state)
{
    // An --out the tool cannot write fails before the key file changes
    run("create_keys", {}, options);
    ToolOptions unwritable = options;
    unwritable.outFile = file("missing/token.txt");
    auto const keyFile = readFile(options.keyFile);
    EXPECT_EQ(
        commandError("create_token", {}, unwritable),
        "Cannot write output file: " + unwritable.outFile->string() + ": " +
            std::generic_category().message(ENOENT));
    EXPECT_EQ(readFile(options.keyFile), keyFile);

    // A directory at --out fails first too: the temporary file beside it
    // could be written, and only the rename over it would fail
    ToolOptions directory = options;
    directory.outFile = file("out-dir");
    std::filesystem::create_directory(*directory.outFile);
    EXPECT_EQ(
        commandError("create_token", {}, directory),
        "Cannot write output file: " + directory.outFile->string() + ": " +
            std::generic_category().message(EISDIR));
    EXPECT_EQ(readFile(options.keyFile), keyFile);

    // With a master key held outside, the same failure comes before the
    // tool asks for a signature
    SigningKeys const holder(KeyType::Ed25519);
    ToolOptions const external = optionsFor(file("external.json"));
    run("create_external", {toBase58(TokenType::NodePublic, holder.publicKey())}, external);
    ToolOptions externalOut = external;
    externalOut.outFile = unwritable.outFile;
    bool asked = false;
    EXPECT_EQ(
        commandError("create_token", {}, externalOut, {[&](std::string const& bytes) {
                         asked = true;
                         return signHex(holder, bytes);
                     }}),
        "Cannot write output file: " + unwritable.outFile->string() + ": " +
            std::generic_category().message(ENOENT));
    EXPECT_FALSE(asked);
    EXPECT_EQ(keys(external).sequence(), 0u);
}

TEST_F(CommandsTest, save_key_file)
{
    namespace fs = std::filesystem;
    auto const ownerOnly = [](fs::path const& f) {
        return (fs::status(f).permissions() & (fs::perms::group_all | fs::perms::others_all)) ==
            fs::perms::none;
    };
    auto const entries = [](fs::path const& folder) {
        return std::distance(fs::directory_iterator(folder), fs::directory_iterator());
    };
    SigningKeys const first(KeyType::Ed25519);
    SigningKeys const second(KeyType::Ed25519);

    // Missing directories are made; the file is owner-only and reads back
    auto const nested = fs::path(file("a/b/validator_keys.json"));
    saveKeyFile(nested, first);
    EXPECT_TRUE(ownerOnly(nested));
    EXPECT_EQ(loadKeyFile(nested).toJson(), first.toJson());
    saveKeyFile(nested, second);
    EXPECT_EQ(loadKeyFile(nested).toJson(), second.toJson());
    EXPECT_EQ(entries(nested.parent_path()), 1);

    // The parent path is a file
    auto const blocked = fs::path(nested.string() + "/keys.json");
    EXPECT_EQ(
        errorOf([&] { saveKeyFile(blocked, first); }),
        "Cannot create directory: " + blocked.parent_path().string());

    // The target is a directory
    auto const directory = fs::path(file("dir"));
    fs::create_directory(directory);
    EXPECT_EQ(
        errorOf([&] { saveKeyFile(directory, first); }),
        "Cannot write key file: " + directory.string() + ": " +
            std::generic_category().message(EISDIR));

    // The target is a symlink: rename would leave the linked file unchanged
    auto const linked = fs::path(file("linked.json"));
    fs::create_symlink(nested, linked);
    EXPECT_EQ(
        errorOf([&] { saveKeyFile(linked, first); }),
        "Refusing to write through a symlink: " + linked.string());

    // A bare file name is written in the working directory
    {
        auto const cwd = fs::current_path();
        fs::current_path(dir.path());
        auto const error = errorOf([&] { saveKeyFile("bare.json", first); });
        fs::current_path(cwd);
        EXPECT_EQ(error, "");
        EXPECT_EQ(loadKeyFile(file("bare.json")).toJson(), first.toJson());
    }

    // A write the file size limit stops fails with its reason, as root too,
    // and leaves the previous file and no temporary file
    {
        rlimit before{};
        ASSERT_EQ(::getrlimit(RLIMIT_FSIZE, &before), 0);
        auto const handler = std::signal(SIGXFSZ, SIG_IGN);
        rlimit const limited{.rlim_cur = 1, .rlim_max = before.rlim_max};
        ASSERT_EQ(::setrlimit(RLIMIT_FSIZE, &limited), 0);
        auto const error = errorOf([&] { saveKeyFile(nested, first); });
        ::setrlimit(RLIMIT_FSIZE, &before);
        std::signal(SIGXFSZ, handler);
        EXPECT_EQ(
            error,
            "Cannot write key file: " + nested.string() + ": " +
                std::generic_category().message(EFBIG));
        EXPECT_EQ(loadKeyFile(nested).toJson(), second.toJson());
        EXPECT_EQ(entries(nested.parent_path()), 1);
    }

    // A write that fails leaves the previous file and no temporary file;
    // skipped as root, which writes into a 0500 directory regardless.
    if (::geteuid() != 0)
    {
        fs::permissions(nested.parent_path(), fs::perms::owner_read | fs::perms::owner_exec);
        EXPECT_EQ(
            errorOf([&] { saveKeyFile(nested, first); }),
            "Cannot write key file: " + nested.string() + ": " +
                std::generic_category().message(EACCES));
        fs::permissions(nested.parent_path(), fs::perms::owner_all);
        EXPECT_EQ(loadKeyFile(nested).toJson(), second.toJson());
        EXPECT_EQ(entries(nested.parent_path()), 1);
    }
}

TEST_F(CommandsTest, create_key_file)
{
    namespace fs = std::filesystem;
    SigningKeys const first(KeyType::Ed25519);
    SigningKeys const second(KeyType::Ed25519);

    auto const keyFile = fs::path(file("new/validator_keys.json"));
    createKeyFile(keyFile, first);
    EXPECT_EQ(
        fs::status(keyFile).permissions() & (fs::perms::group_all | fs::perms::others_all),
        fs::perms::none);
    EXPECT_EQ(
        errorOf([&] { createKeyFile(keyFile, second); }),
        "Refusing to overwrite existing key file: " + keyFile.string());
    EXPECT_EQ(loadKeyFile(keyFile).toJson(), first.toJson());
    // The directory made for the key file is its owner's alone, and no
    // temporary file stays in it
    EXPECT_EQ(fs::status(keyFile.parent_path()).permissions(), fs::perms::owner_all);
    EXPECT_EQ(
        std::distance(fs::directory_iterator(keyFile.parent_path()), fs::directory_iterator()), 1);

    // A directory at the path is refused
    auto const directory = fs::path(file("new/dir"));
    fs::create_directory(directory);
    EXPECT_EQ(
        errorOf([&] { createKeyFile(directory, second); }),
        "Refusing to overwrite existing key file: " + directory.string());

    // A file that takes the name after the check is not replaced
    {
        auto const raced = fs::path(file("new/raced.json"));
        TempFile temp(raced, "key file", FileMode::OwnerOnly);
        temp.write("new");
        writeFile(raced, "taken");
        EXPECT_FALSE(temp.commitNew());
        EXPECT_EQ(readFile(raced), "taken");
    }

    // A link that fails for another reason than a taken name is reported:
    // here the temporary file is gone
    {
        auto const lost = fs::path(file("lost/key.json"));
        fs::create_directory(lost.parent_path());
        TempFile temp(lost, "key file", FileMode::OwnerOnly);
        temp.write("new");
        fs::remove(*fs::directory_iterator(lost.parent_path()));
        EXPECT_EQ(
            errorOf([&] { std::ignore = temp.commitNew(); }),
            "Cannot write key file: " + lost.string() + ": " +
                std::generic_category().message(ENOENT));
        EXPECT_FALSE(fs::exists(lost));
    }

    // A rename that fails is reported the same way
    {
        auto const lost = fs::path(file("renamed/key.json"));
        fs::create_directory(lost.parent_path());
        TempFile temp(lost, "key file", FileMode::OwnerOnly);
        temp.write("new");
        fs::remove(*fs::directory_iterator(lost.parent_path()));
        EXPECT_EQ(
            errorOf([&] { temp.commit(); }),
            "Cannot write key file: " + lost.string() + ": " +
                std::generic_category().message(ENOENT));
        EXPECT_FALSE(fs::exists(lost));
    }
    EXPECT_EQ(
        std::distance(fs::directory_iterator(keyFile.parent_path()), fs::directory_iterator()), 3);

    // A symlink at the path is refused, even one to no file
    auto const dangling = fs::path(file("dangling.json"));
    fs::create_symlink(file("nowhere.json"), dangling);
    EXPECT_EQ(
        errorOf([&] { createKeyFile(dangling, first); }),
        "Refusing to overwrite existing key file: " + dangling.string());
    EXPECT_FALSE(fs::exists(file("nowhere.json")));

    // A name the file system holds but the temporary name beside it exceeds
    // fails with its reason, as root too, and creates no file
    auto const longName = fs::path(file(std::string(250, 'k')));
    EXPECT_EQ(
        errorOf([&] { createKeyFile(longName, first); }),
        "Cannot write key file: " + longName.string() + ": " +
            std::generic_category().message(ENAMETOOLONG));
    EXPECT_FALSE(fs::exists(longName));

    if (::geteuid() != 0)
    {
        auto const sealed = fs::path(file("sealed"));
        fs::create_directory(sealed);
        fs::permissions(sealed, fs::perms::owner_read | fs::perms::owner_exec);
        EXPECT_EQ(
            errorOf([&] { createKeyFile(sealed / "keys.json", first); }),
            "Cannot write key file: " + (sealed / "keys.json").string() + ": " +
                std::generic_category().message(EACCES));
        fs::permissions(sealed, fs::perms::owner_all);
    }
}

TEST_F(CommandsTest, default_key_file)
{
    std::filesystem::path const home = dir.path();
    auto const keyFile = home / ".xrpld" / "validator-keys.json";
    auto const legacy = home / ".ripple" / "validator-keys.json";
    EXPECT_EQ(defaultKeyFile(home), keyFile);

    std::filesystem::create_directories(legacy.parent_path());
    writeFile(legacy, "{}");
    EXPECT_EQ(defaultKeyFile(home), legacy);

    std::filesystem::create_directories(keyFile.parent_path());
    writeFile(keyFile, "{}");
    EXPECT_EQ(defaultKeyFile(home), keyFile);
}

TEST_F(CommandsTest, revoke_keys)
{
    run("create_keys", {}, options);

    // An unwritable output path fails before the keys are revoked
    ToolOptions unwritable = options;
    unwritable.outFile = file("missing/revocation.txt");
    EXPECT_EQ(
        commandError("revoke_keys", {}, unwritable),
        "Cannot write output file: " + unwritable.outFile->string() + ": " +
            std::generic_category().message(ENOENT));
    EXPECT_FALSE(keys(options).isRevoked());

    // The revocation goes to the output file
    ToolOptions toFile = options;
    toFile.outFile = file("revocation.txt");
    auto const first = run("revoke_keys", {}, toFile);
    EXPECT_NE(first.err.find("This will revoke"), std::string::npos);
    EXPECT_NE(first.out.find("written to"), std::string::npos);
    EXPECT_NE(readFile(*toFile.outFile).find("[validator_key_revocation]"), std::string::npos);
    EXPECT_TRUE(keys(options).isRevoked());

    auto const again = run("revoke_keys", {}, options);
    EXPECT_NE(again.err.find("already been revoked"), std::string::npos);
    EXPECT_NE(again.out.find("[validator_key_revocation]"), std::string::npos);
    EXPECT_EQ(commandError("set_domain", {"validator.example.com"}, options), kRevokedOperation);
    EXPECT_EQ(commandError("attest_domain", {}, options), kRevokedOperation);
    EXPECT_NE(run("sign", {"data"}, options).err.find("have been revoked"), std::string::npos);
}

TEST_F(CommandsTest, revocation_loads)
{
    // The printed revocation revokes the master key in a server's manifest cache
    run("create_keys", {}, options);
    auto const masterKey = keys(options).publicKey();
    auto const printed = run("revoke_keys", {}, options);
    auto m = required(
        deserializeManifest(base64Decode(blockBody(printed.out, "validator_key_revocation"))));
    EXPECT_TRUE(m.revoked());
    EXPECT_EQ(m.masterKey, masterKey);

    ManifestCache cache;
    EXPECT_EQ(
        cache.applyManifest(std::move(m), ManifestRateLimitCapPolicy::Uncapped),
        ManifestDisposition::Accepted);
    EXPECT_TRUE(cache.revoked(masterKey));
}

TEST_F(CommandsTest, domain)
{
    run("create_keys", {}, options);
    EXPECT_NE(run("show_manifest", {"hex"}, options).out.find("unavailable"), std::string::npos);
    EXPECT_NE(run("clear_domain", {}, options).out.find("already cleared"), std::string::npos);

    auto const set = run("set_domain", {"validator.example.com"}, options);
    EXPECT_NE(set.out.find("has been set to: validator.example.com"), std::string::npos);
    EXPECT_NE(set.out.find("attestation=\""), std::string::npos);
    EXPECT_NE(set.out.find("[validator_token]"), std::string::npos);
    EXPECT_NE(
        run("set_domain", {"validator.example.com"}, options).out.find("already set"),
        std::string::npos);
    // Each attestation printed is the master key's signature over the attestation data
    auto const loaded = keys(options);
    for (auto const& out : {set.out, run("attest_domain", {}, options).out})
    {
        std::string const open = "attestation=\"";
        auto const begin = out.find(open);
        ASSERT_NE(begin, std::string::npos) << out;
        auto const end = out.find('"', begin + open.size());
        ASSERT_NE(end, std::string::npos) << out;
        auto const signature =
            required(strUnHex(out.substr(begin + open.size(), end - begin - open.size())));
        EXPECT_TRUE(
            verify(loaded.publicKey(), makeSlice(loaded.attestationData()), makeSlice(signature)))
            << out;
    }
    EXPECT_NE(run("show_manifest", {"base64"}, options).out.find("(Base64)"), std::string::npos);
    EXPECT_NE(run("show_manifest", {}, options).out.find("(Base64)"), std::string::npos);
    EXPECT_NE(run("show_manifest", {"hex"}, options).out.find("(Hex)"), std::string::npos);
    EXPECT_EQ(commandError("show_manifest", {"other"}, options), "Unknown encoding 'other'");
    EXPECT_NE(run("clear_domain", {}, options).out.find("has been cleared"), std::string::npos);
    EXPECT_EQ(
        commandError("set_domain", {"-bad.example"}, options),
        "The domain field must use the '[host.][subdomain.]domain.tld' format");

    auto const kp = generateKeyPair(KeyType::Ed25519, randomSeed());
    saveKeyFile(
        options.keyFile,
        SigningKeys(KeyType::Ed25519, kp.second, std::numeric_limits<std::uint32_t>::max() - 1));
    EXPECT_EQ(commandError("set_domain", {"other.example.com"}, options), kExhausted);
}

TEST_F(CommandsTest, ed25519_token_is_for_publishers)
{
    run("create_keys", {}, options);

    ToolOptions ed25519 = options;
    ed25519.tokenKeyType = KeyType::Ed25519;
    auto const created = run("create_token", {}, ed25519).out;
    EXPECT_EQ(created.find(kUpdateConfig), std::string::npos) << created;
    EXPECT_NE(created.find(kForPublishers), std::string::npos) << created;
    EXPECT_NE(created.find("[validator_token]"), std::string::npos) << created;

    // A secp256k1 token keeps the xrpld.cfg instructions
    ToolOptions secp256k1 = options;
    secp256k1.tokenKeyType = KeyType::Secp256k1;
    auto const createdSecp = run("create_token", {}, secp256k1).out;
    EXPECT_NE(createdSecp.find(kUpdateConfig), std::string::npos) << createdSecp;
    EXPECT_EQ(createdSecp.find(kForPublishers), std::string::npos) << createdSecp;

    // set_domain makes a secp256k1 token, as create_token does by default
    auto const domainSecp = run("set_domain", {"other.example.com"}, options).out;
    EXPECT_NE(domainSecp.find(kUpdateConfig), std::string::npos) << domainSecp;
    EXPECT_NE(domainSecp.find(kAlsoUpdateConfig), std::string::npos) << domainSecp;
    EXPECT_EQ(domainSecp.find(kForPublishers), std::string::npos) << domainSecp;
}

TEST_F(CommandsTest, block_line_wrapping)
{
    // An ed25519 token's body length depends on the domain length alone; the
    // first domain whose body fills whole 72-character lines is printed
    // without an empty line inside the block.
    run("create_keys", {}, options);
    ToolOptions ed25519 = options;
    ed25519.tokenKeyType = KeyType::Ed25519;

    std::string const suffix = ".example.com";
    std::string out;
    std::string body;
    for (std::size_t length = 13; length <= 128; ++length)
    {
        // Labels of 'a' of at most 63 characters joined by '.', never an empty label
        std::string domain;
        for (std::size_t remaining = length - suffix.size(); remaining > 0;)
        {
            std::size_t label = std::min<std::size_t>(63, remaining);
            if (remaining - label == 1)
                --label;
            domain.append(label, 'a');
            remaining -= label;
            if (remaining > 0)
            {
                domain.push_back('.');
                --remaining;
            }
        }
        domain += suffix;
        ASSERT_EQ(domain.size(), length);

        auto const set = run("set_domain", {domain}, ed25519);
        ASSERT_EQ(set.rc, EXIT_SUCCESS) << domain;
        body = blockBody(set.out, "validator_token");
        if (!body.empty() && body.size() % 72 == 0)
        {
            out = set.out;
            break;
        }
    }
    ASSERT_FALSE(out.empty()) << "no domain length from 13 to 128 gives a body of whole lines";

    std::string expected =
        "# validator public key: " + toBase58(TokenType::NodePublic, keys(options).publicKey()) +
        "\n\n[validator_token]\n";
    for (std::size_t i = 0; i < body.size(); i += 72)
        expected += body.substr(i, 72) + "\n";
    expected += '\n';

    auto const header = out.find("# validator public key: ");
    ASSERT_NE(header, std::string::npos) << out;
    EXPECT_EQ(out.substr(header), expected);
}

TEST_F(CommandsTest, ed25519_token_file_is_for_publishers)
{
    run("create_keys", {}, options);
    ToolOptions toFile = options;
    toFile.tokenKeyType = KeyType::Ed25519;
    toFile.outFile = file("token.txt");
    auto const out = run("create_token", {}, toFile).out;
    auto const written = out.find("written to");
    ASSERT_NE(written, std::string::npos) << out;
    EXPECT_NE(out.find(kForPublishers, written), std::string::npos) << out;
    EXPECT_EQ(out.find(kUpdateConfig), std::string::npos) << out;
    EXPECT_NE(readFile(*toFile.outFile).find("[validator_token]"), std::string::npos);
}

TEST_F(CommandsTest, external_token_names_what_it_is_for)
{
    // The signer stands in for the hardware holding the master key
    SigningKeys const signer(KeyType::Ed25519);
    for (auto const keyType : {KeyType::Ed25519, KeyType::Secp256k1})
    {
        auto const external = optionsFor(file(std::string(to_string(keyType)) + ".json"));
        run("create_external", {toBase58(TokenType::NodePublic, signer.publicKey())}, external);
        ToolOptions typed = external;
        typed.tokenKeyType = keyType;
        auto const finish = run("create_token", {}, typed, {signedBy(signer)}).out;
        bool const forPublishers = keyType == KeyType::Ed25519;
        EXPECT_EQ(finish.contains(kForPublishers), forPublishers) << finish;
        EXPECT_EQ(finish.contains(kUpdateConfig), !forPublishers) << finish;
        EXPECT_NE(finish.find("[validator_token]"), std::string::npos) << finish;
    }
}

TEST_F(CommandsTest, sign)
{
    run("create_keys", {}, options);
    EXPECT_EQ(
        commandError("sign", {""}, options), "Syntax error: Must specify data string to sign");
    auto const loaded = keys(options);
    EXPECT_EQ(run("sign", {"data"}, options).out, loaded.sign("data") + "\n");
}

TEST_F(CommandsTest, key_type_of_a_new_key_file)
{
    // Without the option the master key is ed25519
    run("create_keys", {}, options);
    EXPECT_EQ(publicKeyType(keys(options).publicKey()), KeyType::Ed25519);

    // A secp256k1 master key makes tokens, attests a domain and is revoked
    auto secp256k1 = optionsFor(file("secp256k1.json"));
    secp256k1.keyType = KeyType::Secp256k1;
    run("create_keys", {}, secp256k1);
    EXPECT_EQ(publicKeyType(keys(secp256k1).publicKey()), KeyType::Secp256k1);
    secp256k1.keyType.reset();
    auto const token = required(
        loadValidatorToken({blockBody(run("create_token", {}, secp256k1).out, "validator_token")}));
    auto const manifest = required(deserializeManifest(base64Decode(token.manifest)));
    EXPECT_TRUE(manifest.verify());
    EXPECT_EQ(manifest.masterKey, keys(secp256k1).publicKey());
    run("set_domain", {"validator.example.com"}, secp256k1);
    EXPECT_NE(run("attest_domain", {}, secp256k1).out.find("attestation=\""), std::string::npos);
    run("revoke_keys", {}, secp256k1);
    EXPECT_TRUE(keys(secp256k1).isRevoked());
}

TEST_F(CommandsTest, falcon_master_keys)
{
    options.keyType = KeyType::Falcon;
    ASSERT_EQ(run("create_keys", {}, options).rc, EXIT_SUCCESS);
    options.keyType.reset();

    // The key file holds a falcon master key and its 1281-byte secret
    json::Value written;
    ASSERT_TRUE(json::Reader().parse(readFile(options.keyFile), written));
    EXPECT_EQ(written["key_type"].asString(), "falcon");
    auto const master = keys(options).publicKey();
    EXPECT_EQ(master.size(), kFalconPublicKeySize);
    EXPECT_EQ(publicKeyType(master), KeyType::Falcon);
    EXPECT_EQ(
        required(parseBase58<SecretKey>(TokenType::NodePrivate, written["secret_key"].asString()))
            .size(),
        kFalconSecretKeySize);

    // A token without --token-key-type has a falcon signing key, with the
    // [validator_key_type] note
    auto const created = run("create_token", {}, options);
    ASSERT_EQ(created.rc, EXIT_SUCCESS);
    EXPECT_NE(created.out.find(kFalconConfig), std::string::npos) << created.out;
    auto const token = required(loadValidatorToken({blockBody(created.out, "validator_token")}));
    EXPECT_EQ(token.validationSecret.size(), kFalconSecretKeySize);
    auto const m = required(deserializeManifest(base64Decode(token.manifest)));
    EXPECT_TRUE(m.verify());
    EXPECT_EQ(m.masterKey, master);
    EXPECT_EQ(required(m.signingKey), derivePublicKey(KeyType::Falcon, token.validationSecret));

    // sign makes a 666-byte signature that verifies under the master key
    auto const signed_ = run("sign", {"data"}, options).out;
    auto const signature = required(strUnHex(signed_.substr(0, signed_.find('\n'))));
    EXPECT_EQ(signature.size(), kFalconSignatureSize);
    EXPECT_TRUE(verify(master, makeSlice(std::string("data")), makeSlice(signature)));

    // set_domain makes a falcon token too, and the attestation verifies
    auto const set = run("set_domain", {"validator.example.com"}, options);
    ASSERT_EQ(set.rc, EXIT_SUCCESS) << set.out;
    EXPECT_NE(set.out.find(kFalconConfig), std::string::npos) << set.out;
    auto const domainToken = required(loadValidatorToken({blockBody(set.out, "validator_token")}));
    auto const domainManifest = required(deserializeManifest(base64Decode(domainToken.manifest)));
    EXPECT_TRUE(domainManifest.verify());
    EXPECT_EQ(domainManifest.domain, "validator.example.com");
    EXPECT_EQ(publicKeyType(required(domainManifest.signingKey)), KeyType::Falcon);
    auto const loaded = keys(options);
    auto const attestation = run("attest_domain", {}, options).out;
    std::string const open = "attestation=\"";
    auto const begin = attestation.find(open);
    ASSERT_NE(begin, std::string::npos) << attestation;
    auto const end = attestation.find('"', begin + open.size());
    EXPECT_TRUE(verify(
        master,
        makeSlice(loaded.attestationData()),
        makeSlice(required(
            strUnHex(attestation.substr(begin + open.size(), end - begin - open.size()))))));

    // --token-key-type still chooses another signing key type
    ToolOptions secp256k1 = options;
    secp256k1.tokenKeyType = KeyType::Secp256k1;
    auto const secpToken = required(
        loadValidatorToken({blockBody(run("create_token", {}, secp256k1).out, "validator_token")}));
    EXPECT_EQ(
        publicKeyType(
            required(required(deserializeManifest(base64Decode(secpToken.manifest))).signingKey)),
        KeyType::Secp256k1);

    // The revocation verifies under the falcon master key
    auto const revoked = run("revoke_keys", {}, options);
    auto const revocation = required(
        deserializeManifest(base64Decode(blockBody(revoked.out, "validator_key_revocation"))));
    EXPECT_TRUE(revocation.verify());
    EXPECT_TRUE(revocation.revoked());
}

TEST_F(CommandsTest, falcon_token_under_another_master)
{
    run("create_keys", {}, options);
    ToolOptions falcon = options;
    falcon.tokenKeyType = KeyType::Falcon;
    auto const created = run("create_token", {}, falcon);
    ASSERT_EQ(created.rc, EXIT_SUCCESS);
    EXPECT_NE(created.out.find(kFalconConfig), std::string::npos) << created.out;
    auto const token = required(loadValidatorToken({blockBody(created.out, "validator_token")}));
    auto const m = required(deserializeManifest(base64Decode(token.manifest)));
    EXPECT_TRUE(m.verify());
    EXPECT_EQ(publicKeyType(m.masterKey), KeyType::Ed25519);
    EXPECT_EQ(required(m.signingKey), derivePublicKey(KeyType::Falcon, token.validationSecret));

    // Under an ed25519 master key the default stays secp256k1
    auto const set = run("set_domain", {"validator.example.com"}, options);
    EXPECT_EQ(set.out.find(kFalconConfig), std::string::npos) << set.out;
    auto const domainToken = required(loadValidatorToken({blockBody(set.out, "validator_token")}));
    EXPECT_EQ(
        publicKeyType(
            required(required(deserializeManifest(base64Decode(domainToken.manifest))).signingKey)),
        KeyType::Secp256k1);
}

TEST_F(CommandsTest, falcon_list_signing)
{
    // A publisher whose master and signing keys are both falcon
    ToolOptions publisher = optionsFor(file("publisher.json"));
    publisher.keyType = KeyType::Falcon;
    run("create_keys", {}, publisher);
    publisher.keyType.reset();
    ToolOptions tokenOut = publisher;
    tokenOut.outFile = file("publisher-token.txt");
    ASSERT_EQ(run("create_token", {}, tokenOut).rc, EXIT_SUCCESS);
    auto const master = keys(publisher).publicKey();

    // A falcon validator listed with its manifest, beside an ed25519 one
    SigningKeys falconValidator(KeyType::Falcon);
    std::vector<ValidatorToken> validators = makeValidators(1);
    validators.push_back(falconValidator.createToken(KeyType::Falcon));
    auto const unsignedList = file("unsigned.json");
    auto const unsignedList2 = file("unsigned2.json");
    writeFile(unsignedList, unsignedListText(validators, 1, netClockNow() + 3600));
    writeFile(unsignedList2, unsignedListText(validators, 2, netClockNow() + 3600));

    ToolOptions signer = optionsFor(publisher.keyFile);
    signer.tokenFile = tokenOut.outFile;
    signer.outFile = file("vl.json");
    ASSERT_EQ(run("sign_list", {unsignedList.string()}, signer).rc, EXIT_SUCCESS);
    json::Value doc;
    ASSERT_TRUE(json::Reader().parse(readFile(*signer.outFile), doc));
    EXPECT_EQ(doc[jss::public_key].asString(), strHex(master));
    EXPECT_EQ(required(strUnHex(doc[jss::signature].asString())).size(), kFalconSignatureSize);

    // verify_list with every check on, the falcon master given as base58 and as hex
    for (auto const& encoded : {toBase58(TokenType::NodePublic, master), strHex(master)})
    {
        ToolOptions verifier = optionsFor(publisher.keyFile);
        verifier.validatorsFile = unsignedList;
        verifier.expectedKey = parsePublicKey(encoded);
        auto const r = run("verify_list", {signer.outFile->string()}, verifier);
        EXPECT_EQ(r.rc, EXIT_SUCCESS) << r.out;
    }
    {
        ToolOptions wrong = optionsFor(publisher.keyFile);
        wrong.expectedKey = SigningKeys(KeyType::Falcon).publicKey();
        EXPECT_EQ(run("verify_list", {signer.outFile->string()}, wrong).rc, EXIT_FAILURE);
    }

    // Version 2, the next list appended in place
    ToolOptions v2 = signer;
    v2.listVersion = 2;
    v2.outFile = file("vl2.json");
    run("sign_list", {unsignedList.string()}, v2);
    v2.appendFile = v2.outFile;
    ASSERT_EQ(run("sign_list", {unsignedList2.string()}, v2).rc, EXIT_SUCCESS);
    ToolOptions verifier = optionsFor(publisher.keyFile);
    verifier.expectedKey = master;
    auto const r = run("verify_list", {v2.outFile->string()}, verifier);
    EXPECT_EQ(r.rc, EXIT_SUCCESS) << r.out;

    // A token whose falcon signing key is paired with a secret of another
    // type's size does not sign
    ToolOptions wrongSecret = signer;
    wrongSecret.tokenFile = file("wrong-secret-token.txt");
    writeFile(
        *wrongSecret.tokenFile,
        "[validator_token]\n" +
            tokenToBase64(
                ValidatorToken{
                    .manifest = loadTokenFile(*tokenOut.outFile).manifest,
                    .validationSecret = generateSecretKey(KeyType::Ed25519, randomSeed()),
                }) +
            "\n");
    EXPECT_EQ(
        commandError("sign_list", {unsignedList.string()}, wrongSecret),
        "The token's secret does not match its manifest");
}

TEST_F(CommandsTest, falcon_on_the_command_line)
{
    auto const keyFile = file("cli-falcon.json");
    auto const created =
        runBinary(dir, {"--keyfile", keyFile.string(), "--key-type", "falcon", "create_keys"});
    EXPECT_EQ(created.rc, EXIT_SUCCESS) << created.err;
    EXPECT_EQ(publicKeyType(loadKeyFile(keyFile).publicKey()), KeyType::Falcon);

    // The help names falcon for both key type options; the help wraps its
    // lines, so runs of white space are read as one space
    auto const help = runBinary(dir, {"--help"});
    std::string text;
    for (char const c : help.out)
    {
        bool const space = c == ' ' || c == '\n';
        if (!space || (!text.empty() && text.back() != ' '))
            text += space ? ' ' : c;
    }
    EXPECT_NE(
        text.find("ed25519 (default), secp256k1, falcon or sphincs (create_keys)"),
        std::string::npos)
        << help.out;
    EXPECT_NE(text.find("falcon (the default under a falcon master key;"), std::string::npos)
        << help.out;
}

TEST_F(CommandsTest, sphincs_master_keys)
{
    options.keyType = KeyType::Sphincs;
    ASSERT_EQ(run("create_keys", {}, options).rc, EXIT_SUCCESS);
    options.keyType.reset();

    // The key file holds a sphincs master key and its 64-byte secret
    json::Value written;
    ASSERT_TRUE(json::Reader().parse(readFile(options.keyFile), written));
    EXPECT_EQ(written["key_type"].asString(), "sphincs");
    auto const master = keys(options).publicKey();
    EXPECT_EQ(master.size(), kSphincsPublicKeySize);
    EXPECT_EQ(master.data()[0], 0xF5);
    EXPECT_EQ(publicKeyType(master), KeyType::Sphincs);
    EXPECT_EQ(
        required(parseBase58<SecretKey>(TokenType::NodePrivate, written["secret_key"].asString()))
            .size(),
        kSphincsSecretKeySize);

    // A token without --token-key-type has a sphincs signing key, with the
    // [validator_key_type] note, and its manifest is within the bound
    auto const created = run("create_token", {}, options);
    ASSERT_EQ(created.rc, EXIT_SUCCESS);
    EXPECT_NE(created.out.find(kSphincsConfig), std::string::npos) << created.out;
    auto const token = required(loadValidatorToken({blockBody(created.out, "validator_token")}));
    EXPECT_EQ(token.validationSecret.size(), kSphincsSecretKeySize);
    auto const raw = base64Decode(token.manifest);
    EXPECT_LE(raw.size(), kMaxSphincsManifestBytes);
    auto const m = required(deserializeManifest(raw));
    EXPECT_TRUE(m.verify());
    EXPECT_EQ(m.masterKey, master);
    EXPECT_EQ(required(m.signingKey), derivePublicKey(KeyType::Sphincs, token.validationSecret));

    // sign makes a 7856-byte signature that verifies under the master key
    auto const signed_ = run("sign", {"data"}, options).out;
    auto const signature = required(strUnHex(signed_.substr(0, signed_.find('\n'))));
    EXPECT_EQ(signature.size(), kSphincsSignatureSize);
    EXPECT_TRUE(verify(master, makeSlice(std::string("data")), makeSlice(signature)));

    // set_domain makes a sphincs token too
    auto const set = run("set_domain", {"validator.example.com"}, options);
    ASSERT_EQ(set.rc, EXIT_SUCCESS) << set.out;
    EXPECT_NE(set.out.find(kSphincsConfig), std::string::npos) << set.out;
    auto const domainToken = required(loadValidatorToken({blockBody(set.out, "validator_token")}));
    auto const domainManifest = required(deserializeManifest(base64Decode(domainToken.manifest)));
    EXPECT_TRUE(domainManifest.verify());
    EXPECT_EQ(publicKeyType(required(domainManifest.signingKey)), KeyType::Sphincs);

    // --token-key-type falcon keeps the master key SLH-DSA with a faster
    // signing key
    ToolOptions falcon = options;
    falcon.tokenKeyType = KeyType::Falcon;
    auto const falconCreated = run("create_token", {}, falcon);
    ASSERT_EQ(falconCreated.rc, EXIT_SUCCESS);
    EXPECT_NE(falconCreated.out.find(kFalconConfig), std::string::npos) << falconCreated.out;
    auto const falconToken =
        required(loadValidatorToken({blockBody(falconCreated.out, "validator_token")}));
    auto const falconManifest = required(deserializeManifest(base64Decode(falconToken.manifest)));
    EXPECT_TRUE(falconManifest.verify());
    EXPECT_EQ(falconManifest.masterKey, master);
    EXPECT_EQ(publicKeyType(required(falconManifest.signingKey)), KeyType::Falcon);

    // The revocation verifies under the sphincs master key
    auto const revoked = run("revoke_keys", {}, options);
    auto const revocation = required(
        deserializeManifest(base64Decode(blockBody(revoked.out, "validator_key_revocation"))));
    EXPECT_TRUE(revocation.verify());
    EXPECT_TRUE(revocation.revoked());
}

TEST_F(CommandsTest, sphincs_token_under_another_master)
{
    run("create_keys", {}, options);
    ToolOptions sphincs = options;
    sphincs.tokenKeyType = KeyType::Sphincs;
    auto const created = run("create_token", {}, sphincs);
    ASSERT_EQ(created.rc, EXIT_SUCCESS);
    EXPECT_NE(created.out.find(kSphincsConfig), std::string::npos) << created.out;
    auto const token = required(loadValidatorToken({blockBody(created.out, "validator_token")}));
    auto const m = required(deserializeManifest(base64Decode(token.manifest)));
    EXPECT_TRUE(m.verify());
    EXPECT_EQ(publicKeyType(m.masterKey), KeyType::Ed25519);
    EXPECT_EQ(required(m.signingKey), derivePublicKey(KeyType::Sphincs, token.validationSecret));
}

TEST_F(CommandsTest, sphincs_list_signing)
{
    // A publisher whose master and signing keys are both sphincs
    ToolOptions publisher = optionsFor(file("publisher.json"));
    publisher.keyType = KeyType::Sphincs;
    run("create_keys", {}, publisher);
    publisher.keyType.reset();
    ToolOptions tokenOut = publisher;
    tokenOut.outFile = file("publisher-token.txt");
    ASSERT_EQ(run("create_token", {}, tokenOut).rc, EXIT_SUCCESS);
    auto const master = keys(publisher).publicKey();

    // A sphincs and a falcon validator listed with their manifests, beside an
    // ed25519 one
    SigningKeys sphincsValidator(KeyType::Sphincs);
    SigningKeys falconValidator(KeyType::Falcon);
    std::vector<ValidatorToken> validators = makeValidators(1);
    validators.push_back(sphincsValidator.createToken(KeyType::Sphincs));
    validators.push_back(falconValidator.createToken(KeyType::Falcon));
    auto const unsignedList = file("unsigned.json");
    writeFile(unsignedList, unsignedListText(validators, 1, netClockNow() + 3600));

    ToolOptions signer = optionsFor(publisher.keyFile);
    signer.tokenFile = tokenOut.outFile;
    signer.outFile = file("vl.json");
    ASSERT_EQ(run("sign_list", {unsignedList.string()}, signer).rc, EXIT_SUCCESS);
    json::Value doc;
    ASSERT_TRUE(json::Reader().parse(readFile(*signer.outFile), doc));
    EXPECT_EQ(doc[jss::public_key].asString(), strHex(master));
    EXPECT_EQ(required(strUnHex(doc[jss::signature].asString())).size(), kSphincsSignatureSize);

    // verify_list with every check on, the sphincs master given as base58 and as hex
    for (auto const& encoded : {toBase58(TokenType::NodePublic, master), strHex(master)})
    {
        ToolOptions verifier = optionsFor(publisher.keyFile);
        verifier.validatorsFile = unsignedList;
        verifier.expectedKey = parsePublicKey(encoded);
        auto const r = run("verify_list", {signer.outFile->string()}, verifier);
        EXPECT_EQ(r.rc, EXIT_SUCCESS) << r.out;
    }
    {
        ToolOptions wrong = optionsFor(publisher.keyFile);
        wrong.expectedKey = SigningKeys(KeyType::Sphincs).publicKey();
        EXPECT_EQ(run("verify_list", {signer.outFile->string()}, wrong).rc, EXIT_FAILURE);
    }
}

TEST_F(CommandsTest, sphincs_on_the_command_line)
{
    auto const keyFile = file("cli-sphincs.json");
    auto const created =
        runBinary(dir, {"--keyfile", keyFile.string(), "--key-type", "sphincs", "create_keys"});
    EXPECT_EQ(created.rc, EXIT_SUCCESS) << created.err;
    EXPECT_EQ(publicKeyType(loadKeyFile(keyFile).publicKey()), KeyType::Sphincs);

    // The help names sphincs for the token key type; the help wraps its lines,
    // so runs of white space are read as one space
    auto const help = runBinary(dir, {"--help"});
    std::string text;
    for (char const c : help.out)
    {
        bool const space = c == ' ' || c == '\n';
        if (!space || (!text.empty() && text.back() != ' '))
            text += space ? ' ' : c;
    }
    EXPECT_NE(text.find("sphincs (the default under a sphincs master key;"), std::string::npos)
        << help.out;
}

TEST_F(CommandsTest, token_sequence_of_a_new_key_file)
{
    // The last sequence that leaves room for one token below the revocation
    auto last = options;
    last.tokenSequence = std::numeric_limits<std::uint32_t>::max() - 2;
    run("create_keys", {}, last);
    EXPECT_EQ(keys(last).sequence(), std::numeric_limits<std::uint32_t>::max() - 2);
    run("create_token", {}, last);
    EXPECT_EQ(keys(last).sequence(), std::numeric_limits<std::uint32_t>::max() - 1);

    auto external = optionsFor(file("external.json"));
    external.tokenSequence = 7;
    run("create_external", {strHex(randomKeyPair(KeyType::Ed25519).first)}, external);
    EXPECT_EQ(keys(external).sequence(), 7u);
}

TEST_F(CommandsTest, show_manifest_names_the_manifests_sequence)
{
    run("create_keys", {}, options);
    // The encoding is checked before the key file has a manifest
    EXPECT_EQ(commandError("show_manifest", {"other"}, options), "Unknown encoding 'other'");

    run("create_token", {}, options);
    EXPECT_TRUE(run("show_manifest", {}, options).out.starts_with("Manifest #1 (Base64):\n"));
    run("revoke_keys", {}, options);
    EXPECT_TRUE(
        run("show_manifest", {"hex"}, options).out.starts_with("Manifest #4294967295 (Hex):\n"));
}

TEST_F(CommandsTest, sign_list_refuses_a_document_verify_list_cannot_read)
{
    run("create_keys", {}, options);
    auto signer = options;
    signer.tokenKeyType = KeyType::Ed25519;
    signer.outFile = file("token.txt");
    run("create_token", {}, signer);

    // Keys without manifests, so the list fits the read limit and its
    // base64 blob does not
    std::string entries;
    for (int i = 0; i < 40000; ++i)
    {
        entries += std::string(i == 0 ? "" : ",") + R"({"validation_public_key":")" +
            strHex(randomKeyPair(KeyType::Ed25519).first) + "\"}";
    }
    auto const list = file("large.json");
    writeFile(
        list,
        R"({"sequence":1,"expiration":)" + std::to_string(netClockNow() + 3600) +
            R"(,"validators":[)" + entries + "]}");
    auto large = optionsFor(options.keyFile);
    large.tokenFile = file("token.txt");
    large.outFile = file("large-signed.json");
    EXPECT_EQ(
        commandError("sign_list", {list.string()}, large),
        "The signed list is larger than 4194304 bytes");
    EXPECT_FALSE(std::filesystem::exists(*large.outFile));
}

TEST_F(CommandsTest, list_commands)
{
    // The publisher: a key file and a token carrying an ed25519 signing key
    ToolOptions const publisher = optionsFor(file("publisher.json"));
    run("create_keys", {}, publisher);
    ToolOptions tokenOut = publisher;
    tokenOut.tokenKeyType = KeyType::Ed25519;
    tokenOut.outFile = file("publisher-token.txt");
    run("create_token", {}, tokenOut);
    ToolOptions listSigner = publisher;
    listSigner.tokenFile = tokenOut.outFile;
    auto const master = keys(publisher).publicKey();

    // Three lists with rising sequences, over the same validators
    auto const validators = makeValidators(2);
    auto const now = netClockNow();
    auto const unsignedList = file("unsigned.json");
    auto const unsignedList2 = file("unsigned2.json");
    auto const unsignedList3 = file("unsigned3.json");
    writeFile(unsignedList, unsignedListText(validators, 2026091301, now + 3600));
    writeFile(unsignedList2, unsignedListText(validators, 2026091302, now + 3600));
    writeFile(unsignedList3, unsignedListText(validators, 2026091303, now + 3600));

    EXPECT_EQ(
        commandError("sign_list", {unsignedList.string()}, publisher),
        "Syntax error: sign_list needs --token-file or --manifest-file, and not both");

    // Sign to a file readable by everyone, then verify with every check on
    ToolOptions signer = listSigner;
    signer.outFile = file("vl.json");
    EXPECT_NE(
        run("sign_list", {unsignedList.string()}, signer).out.find("written to"),
        std::string::npos);
    EXPECT_EQ(
        std::filesystem::status(*signer.outFile).permissions() &
            std::filesystem::perms::others_read,
        std::filesystem::perms::others_read);

    ToolOptions verifier = optionsFor(publisher.keyFile);
    verifier.validatorsFile = unsignedList;
    verifier.expectedKey = master;
    auto const verified = run("verify_list", {signer.outFile->string()}, verifier);
    EXPECT_EQ(verified.rc, EXIT_SUCCESS) << verified.out;
    {
        ToolOptions wrong = verifier;
        wrong.expectedKey = SigningKeys(KeyType::Ed25519).publicKey();
        EXPECT_EQ(run("verify_list", {signer.outFile->string()}, wrong).rc, EXIT_FAILURE);
    }
    {
        // Without --validators the list is verified without a roster to compare
        ToolOptions noRoster = verifier;
        noRoster.validatorsFile.reset();
        auto const r = run("verify_list", {signer.outFile->string()}, noRoster);
        EXPECT_EQ(r.rc, EXIT_SUCCESS) << r.out;
    }

    // To stdout without --out
    {
        auto const r = run("sign_list", {unsignedList.string()}, listSigner);
        json::Reader reader;
        json::Value jv;
        EXPECT_TRUE(reader.parse(r.out, jv)) << r.out;
        EXPECT_EQ(jv[jss::public_key].asString(), strHex(master));
    }

    // Version 2, the next list appended in place; after a key rotation the
    // document under the older manifest is refused
    ToolOptions v2 = signer;
    v2.listVersion = 2;
    v2.outFile = file("vl2.json");
    run("sign_list", {unsignedList.string()}, v2);
    v2.appendFile = v2.outFile;
    EXPECT_EQ(run("sign_list", {unsignedList2.string()}, v2).rc, EXIT_SUCCESS);
    {
        auto const r = run("verify_list", {v2.outFile->string()}, verifier);
        EXPECT_EQ(r.rc, EXIT_SUCCESS) << r.out;
        json::Reader reader;
        json::Value report;
        reader.parse(r.out, report);
        EXPECT_EQ(report["blobs"].size(), 2u);
    }
    {
        ToolOptions rotated = tokenOut;
        rotated.outFile = file("publisher-token-2.txt");
        run("create_token", {}, rotated);
        ToolOptions append = v2;
        append.tokenFile = rotated.outFile;
        append.appendFile = v2.outFile;
        append.outFile = file("vl2c.json");
        EXPECT_EQ(
            commandError("sign_list", {unsignedList3.string()}, append),
            "The list to append to holds a blob under an older manifest; sign its lists again "
            "with this token, without --append");
    }

    // Output paths that cannot be opened, inputs that cannot be read
    {
        ToolOptions bad = signer;
        bad.outFile = file("missing/vl.json");
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, bad),
            "Cannot write output file: " + bad.outFile->string() + ": " +
                std::generic_category().message(ENOENT));

        // The output may not replace the list it signs
        bad.outFile = unsignedList;
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, bad),
            "--out names an input file: " + unsignedList.string());

        // A failed command leaves an existing output as it was
        bad.outFile = file("kept.json");
        writeFile(*bad.outFile, "previous");
        EXPECT_EQ(
            commandError("sign_list", {file("missing.json").string()}, bad),
            "Failed to open file: " + file("missing.json").string() + ": " +
                std::generic_category().message(ENOENT));
        EXPECT_EQ(readFile(*bad.outFile), "previous");
        for (auto const& entry : std::filesystem::directory_iterator(bad.outFile->parent_path()))
        {
            EXPECT_FALSE(entry.path().filename().string().starts_with("kept.json."))
                << entry.path();
        }

        // The output may not replace the token it signs with
        bad.outFile = *signer.tokenFile;
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, bad),
            "--out names an input file: " + signer.tokenFile->string());
    }
    EXPECT_EQ(
        commandError("verify_list", {file("missing.json").string()}, verifier),
        "Failed to open file: " + file("missing.json").string() + ": " +
            std::generic_category().message(ENOENT));
    writeFile(file("not.json"), "nope\n");
    EXPECT_EQ(
        commandError("verify_list", {file("not.json").string()}, verifier),
        "Not a JSON document: " + file("not.json").string());

    // Tokens that cannot sign a list: an invalid manifest, a secret of another key
    auto const writeToken = [&](std::filesystem::path const& path, ValidatorToken const& token) {
        writeFile(path, "[validator_token]\n" + tokenToBase64(token) + "\n");
    };
    auto const secret = generateSecretKey(KeyType::Ed25519, randomSeed());
    {
        ToolOptions badManifest = signer;
        badManifest.tokenFile = file("bad-manifest-token.txt");
        writeToken(
            *badManifest.tokenFile, ValidatorToken{.manifest = "AAAA", .validationSecret = secret});
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, badManifest),
            "The token's manifest is not valid");

        // A manifest that deserializes but whose master signature does not verify
        auto const forger = generateKeyPair(KeyType::Ed25519, randomSeed());
        auto const signing = generateKeyPair(KeyType::Ed25519, randomSeed());
        auto const forged =
            makeManifest(forger.first, randomSecretKey(), signing.first, signing.second, 1);
        ASSERT_TRUE(deserializeManifest(forged).has_value());
        ToolOptions unverified = signer;
        unverified.tokenFile = file("unverified-token.txt");
        writeToken(
            *unverified.tokenFile,
            ValidatorToken{.manifest = base64Encode(forged), .validationSecret = signing.second});
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, unverified),
            "The token's manifest is not valid");

        // A revocation carries no signing key
        auto const revocation = makeRevocation(forger.first, forger.second);
        ASSERT_TRUE(required(deserializeManifest(revocation)).verify());
        ToolOptions revoked = signer;
        revoked.tokenFile = file("revocation-token.txt");
        writeToken(
            *revoked.tokenFile,
            ValidatorToken{.manifest = base64Encode(revocation), .validationSecret = secret});
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, revoked),
            "The token's manifest is not valid");
        ToolOptions wrongSecret = signer;
        wrongSecret.tokenFile = file("wrong-secret-token.txt");
        writeToken(
            *wrongSecret.tokenFile,
            ValidatorToken{
                .manifest = loadTokenFile(*listSigner.tokenFile).manifest,
                .validationSecret = secret,
            });
        EXPECT_EQ(
            commandError("sign_list", {unsignedList.string()}, wrongSecret),
            "The token's secret does not match its manifest");
    }
}

TEST_F(CommandsTest, sign_list_refuses_expired_list)
{
    std::string const expired =
        R"(The list's "expiration" is not after now; a server would take it as expired)";

    ToolOptions const keyFile = optionsFor(file("publisher.json"));
    run("create_keys", {}, keyFile);
    ToolOptions tokenOut = keyFile;
    tokenOut.tokenKeyType = KeyType::Ed25519;
    tokenOut.outFile = file("publisher-token.txt");
    run("create_token", {}, tokenOut);
    ToolOptions publisher = keyFile;
    publisher.tokenFile = tokenOut.outFile;

    // An external signing key delegated by a second master key
    ToolOptions const delegator = optionsFor(file("delegator.json"));
    run("create_keys", {}, delegator);
    SigningKeys const external(KeyType::Ed25519);
    ToolOptions delegate = delegator;
    delegate.signingKey = external.publicKey();
    delegate.outFile = file("manifest.txt");
    run("create_token", {}, delegate, {signedBy(external)});

    auto const validators = makeValidators(2);
    auto const now = netClockNow();
    auto const current = file("current.json");
    auto const stale = file("expired.json");
    writeFile(current, unsignedListText(validators, 1, now + 3600));
    writeFile(stale, unsignedListText(validators, 2, now - 1));

    ToolOptions signer = publisher;
    signer.outFile = file("vl.json");
    EXPECT_EQ(commandError("sign_list", {stale.string()}, signer), expired);
    EXPECT_FALSE(std::filesystem::exists(*signer.outFile));

    // The list is refused before the tool asks the signing key's holder
    ToolOptions hardware = optionsFor(delegator.keyFile);
    hardware.manifestFile = delegate.outFile;
    hardware.outFile = file("vl-external.json");
    bool asked = false;
    EXPECT_EQ(
        commandError("sign_list", {stale.string()}, hardware, {[&](std::string const& bytes) {
                         asked = true;
                         return signHex(external, bytes);
                     }}),
        expired);
    EXPECT_FALSE(asked);
    EXPECT_FALSE(std::filesystem::exists(*hardware.outFile));

    // A version 2 document holding a current list refuses an expired one appended
    ToolOptions v2 = publisher;
    v2.listVersion = 2;
    v2.outFile = file("vl2.json");
    ASSERT_EQ(run("sign_list", {current.string()}, v2).rc, EXIT_SUCCESS);
    v2.appendFile = v2.outFile;
    v2.outFile = file("vl2b.json");
    EXPECT_EQ(commandError("sign_list", {stale.string()}, v2), expired);
    EXPECT_FALSE(std::filesystem::exists(*v2.outFile));
}

TEST_F(CommandsTest, external_list_signing)
{
    // The master key delegates to a signing key it never holds; that key's
    // holder then signs each list.
    ToolOptions const publisher = optionsFor(file("publisher.json"));
    run("create_keys", {}, publisher);
    SigningKeys const external(KeyType::Ed25519);
    ToolOptions delegate = publisher;
    delegate.signingKey = external.publicKey();
    delegate.outFile = file("manifest.txt");
    run("create_token", {}, delegate, {signedBy(external)});

    auto const validators = makeValidators(2);
    auto const now = netClockNow();
    auto const unsignedList = file("unsigned.json");
    auto const unsignedList2 = file("unsigned2.json");
    auto const unsignedList3 = file("unsigned3.json");
    writeFile(unsignedList, unsignedListText(validators, 2026091301, now + 3600));
    writeFile(unsignedList2, unsignedListText(validators, 2026091302, now + 3600));
    writeFile(unsignedList3, unsignedListText(validators, 2026091303, now + 3600));

    // A list is signed with a token or with a manifest, and not with both
    ToolOptions hardware = optionsFor(publisher.keyFile);
    hardware.manifestFile = delegate.outFile;
    ToolOptions both = hardware;
    both.tokenFile = file("token.txt");
    EXPECT_EQ(
        commandError("sign_list", {unsignedList.string()}, both),
        "Syntax error: sign_list needs --token-file or --manifest-file, and not both");

    // The bytes the tool asks a signature for are the list's
    hardware.outFile = file("vl.json");
    std::string asked;
    auto const signedList =
        run("sign_list",
            {unsignedList.string()},
            hardware,
            {
                [&](std::string const& bytes) {
                    asked = bytes;
                    return signHex(external, bytes);
                },
            });
    EXPECT_EQ(signedList.rc, EXIT_SUCCESS);
    EXPECT_EQ(asked, strHex(makeSlice(loadUnsignedList(unsignedList).bytes)));
    EXPECT_EQ(
        signedList.err,
        "Sign the bytes above with the signing key and enter the signature, as hex or base64:\n");

    // No signature and the master key's signature write no list
    hardware.outFile = file("vl-refused.json");
    EXPECT_EQ(commandError("sign_list", {unsignedList.string()}, hardware), "No signature given");
    auto const master = keys(publisher);
    EXPECT_EQ(
        commandError("sign_list", {unsignedList.string()}, hardware, {signedBy(master)}),
        "The signature does not verify under the manifest's signing key");
    EXPECT_FALSE(std::filesystem::exists(*hardware.outFile));
    hardware.outFile = file("vl.json");

    ToolOptions aliasedManifest = hardware;
    aliasedManifest.outFile = *hardware.manifestFile;
    EXPECT_EQ(
        commandError("sign_list", {unsignedList.string()}, aliasedManifest, {signedBy(external)}),
        "--out names an input file: " + hardware.manifestFile->string());
    ToolOptions aliasedList = hardware;
    aliasedList.outFile = unsignedList;
    EXPECT_EQ(
        commandError("sign_list", {unsignedList.string()}, aliasedList, {signedBy(external)}),
        "--out names an input file: " + unsignedList.string());
    ToolOptions verifier = optionsFor(publisher.keyFile);
    verifier.validatorsFile = unsignedList;
    EXPECT_EQ(run("verify_list", {hardware.outFile->string()}, verifier).rc, EXIT_SUCCESS);

    // A version 2 append under the same manifest works; after a rotation the
    // document under the older manifest is refused
    ToolOptions v2 = hardware;
    v2.listVersion = 2;
    v2.outFile = file("vl2.json");
    run("sign_list", {unsignedList.string()}, v2, {signedBy(external)});
    v2.appendFile = v2.outFile;
    v2.outFile = file("vl2b.json");
    run("sign_list", {unsignedList2.string()}, v2, {signedBy(external)});
    EXPECT_EQ(run("verify_list", {v2.outFile->string()}, verifier).rc, EXIT_SUCCESS);
    {
        ToolOptions rotated = publisher;
        rotated.outFile = file("token.txt");
        run("create_token", {}, rotated);
        ToolOptions append = v2;
        append.manifestFile.reset();
        append.tokenFile = rotated.outFile;
        append.appendFile = v2.outFile;
        append.outFile = file("vl2c.json");
        EXPECT_EQ(
            commandError("sign_list", {unsignedList3.string()}, append),
            "The list to append to holds a blob under an older manifest; sign its lists again "
            "with this token, without --append");
    }

    // A revoked manifest signs nothing
    SigningKeys revokedKeys(KeyType::Ed25519);
    ToolOptions revoked = optionsFor(publisher.keyFile);
    revoked.manifestFile = file("revoked-manifest.txt");
    writeFile(*revoked.manifestFile, revokedKeys.revoke() + "\n");
    EXPECT_EQ(
        commandError("sign_list", {unsignedList.string()}, revoked, {signedBy(external)}),
        "The manifest is revoked");
}

TEST_F(CommandsTest, cli)
{
    constexpr int kUsage = 2;
    auto const version = runBinary(dir, {"--version"});
    EXPECT_EQ(version.rc, EXIT_SUCCESS);
    EXPECT_NE(version.out.find("validator-keys version"), std::string::npos);

    auto const help = runBinary(dir, {"--help"});
    EXPECT_EQ(help.rc, EXIT_SUCCESS);
    EXPECT_NE(help.out.find("Commands:"), std::string::npos);
    EXPECT_NE(help.out.find("  sign_list <unsigned list>\n"), std::string::npos);

    auto const noCommand = runBinary(dir, {});
    EXPECT_EQ(noCommand.rc, kUsage);
    EXPECT_NE(noCommand.err.find("Commands:"), std::string::npos);

    auto const bogus = runBinary(dir, {"--bogus"});
    EXPECT_EQ(bogus.rc, kUsage);
    EXPECT_NE(bogus.err.find("validator-keys: unrecognised option '--bogus'"), std::string::npos)
        << bogus.err;

    auto const badNumber = runBinary(dir, {"--list-version", "x", "sign_list", "l"});
    EXPECT_EQ(badNumber.rc, kUsage);
    EXPECT_NE(badNumber.err.find("list-version"), std::string::npos) << badNumber.err;

    auto const usage = [&](std::vector<std::string> const& args, std::string const& message) {
        auto const r = runBinary(dir, args);
        EXPECT_EQ(r.rc, kUsage) << r.err;
        EXPECT_EQ(r.err, message + "\n");
    };
    std::string const key = options.keyFile.string();
    usage({"--keyfile", key, "unknown"}, "Unknown command: unknown");
    usage({"--keyfile", key, "create_keys", "x"}, "Syntax error: Wrong number of arguments");
    usage({"--keyfile", key, "--token-key-type", "foo", "create_token"}, "Unknown key type: foo");
    usage({"--list-version", "3", "sign_list", "l"}, "Unknown list version: 3");
    for (auto const* version : {"1", "2"})
    {
        auto const known = runBinary(dir, {"--list-version", version, "sign_list", "l"});
        EXPECT_EQ(known.rc, kUsage);
        EXPECT_EQ(
            known.err,
            "Syntax error: sign_list needs --token-file or --manifest-file, and not both\n");
    }
    usage(
        {"--keyfile", key, "--token-sequence", "4294967294", "create_keys"},
        "The token sequence is too high for another token: 4294967294");
    usage(
        {"--keyfile", key, "--token-sequence", "1", "create_token"},
        "Syntax error: --token-sequence does not apply to create_token");
    usage(
        {"--keyfile", key, "create_token", "--signing-key", "nope"},
        "Unable to parse public key: nope");
    usage(
        {
            "--keyfile",
            key,
            "create_keys",
            "--signing-key",
            strHex(randomKeyPair(KeyType::Ed25519).first),
        },
        "Syntax error: --signing-key does not apply to create_keys");
    usage({"--keyfile", key, "--key-type", "uov", "create_keys"}, "Unknown key type: uov");
    {
        auto const typed = runBinary(
            dir, {"--keyfile", file("typed.json"), "--key-type", "secp256k1", "create_keys"});
        EXPECT_EQ(typed.rc, EXIT_SUCCESS) << typed.err;
        EXPECT_EQ(publicKeyType(loadKeyFile(file("typed.json")).publicKey()), KeyType::Secp256k1);
    }
    usage(
        {
            "--keyfile",
            key,
            "--token-key-type",
            "ed25519",
            "create_token",
            "--signing-key",
            strHex(randomKeyPair(KeyType::Ed25519).first),
        },
        "Syntax error: --token-key-type does not apply with --signing-key");
    usage(
        {"sign_list", "l"},
        "Syntax error: sign_list needs --token-file or --manifest-file, and not both");
    usage(
        {"--keyfile", key, "--key-type", "ed25519", "create_token"},
        "Syntax error: --key-type does not apply to create_token");
    usage(
        {"--keyfile", key, "attest_domain", "--out", "o"},
        "Syntax error: --out does not apply to attest_domain");
    usage(
        {"verify_list", "l", "--token-file", "t"},
        "Syntax error: --token-file does not apply to verify_list");
    usage(
        {"verify_list", "l", "--keyfile", key},
        "Syntax error: --keyfile does not apply to verify_list");
    usage(
        {"--keyfile", key, "--token-key-type", "secp256k1", "create_keys"},
        "Syntax error: --token-key-type does not apply to create_keys");
    EXPECT_FALSE(std::filesystem::exists(options.keyFile));

    // A command that uses the key file needs HOME or --keyfile
    auto const noHome = runBinary(dir, {"create_keys"}, std::vector<std::string>{"PATH=/usr/bin"});
    EXPECT_EQ(noHome.rc, kUsage);
    EXPECT_EQ(noHome.err, "HOME is not set; give --keyfile\n");
    auto const emptyHome =
        runBinary(dir, {"create_keys"}, std::vector<std::string>{"PATH=/usr/bin", "HOME="});
    EXPECT_EQ(emptyHome.rc, kUsage);
    EXPECT_EQ(emptyHome.err, "HOME is not set; give --keyfile\n");

    // Without --keyfile the key file is the default one under HOME
    auto const home = std::filesystem::path(file("home"));
    auto const withHome = runBinary(
        dir, {"create_keys"}, std::vector<std::string>{"PATH=/usr/bin", "HOME=" + home.string()});
    EXPECT_EQ(withHome.rc, EXIT_SUCCESS) << withHome.err;
    EXPECT_EQ(
        withHome.out.find(
            "Validator keys stored in " + (home / ".xrpld" / "validator-keys.json").string()),
        0u);
    EXPECT_FALSE(loadKeyFile(home / ".xrpld" / "validator-keys.json").isRevoked());

    // A refused command exits 1
    auto const missing = runBinary(dir, {"--keyfile", key, "create_token"});
    EXPECT_EQ(missing.rc, EXIT_FAILURE);
    EXPECT_EQ(
        missing.err,
        "Failed to open file: " + key + ": " + std::generic_category().message(ENOENT) + "\n");
}

// Every call xrpld-publisher makes, in its argument order, and the output it
// parses from each.
TEST_F(CommandsTest, publisher_contract)
{
    auto const call = [&](std::vector<std::string> const& args) {
        auto r = runBinary(dir, args);
        EXPECT_EQ(r.rc, EXIT_SUCCESS) << r.err;
        return r;
    };
    auto const shownManifest = [&](std::string const& keyFile) {
        auto const out = call({"--keyfile", keyFile, "show_manifest", "base64"}).out;
        auto const pos = out.find("Manifest #");
        EXPECT_NE(pos, std::string::npos) << out;
        return out.substr(pos, out.find("\n\n", pos) - pos);
    };
    auto const parseJson = [](std::string const& text) {
        json::Value v;
        EXPECT_TRUE(json::Reader().parse(text, v)) << text;
        return v;
    };

    // init and create-validator with a key file the tool keeps
    std::string const key = file("key.json");
    call({"--keyfile", key, "create_keys"});
    call({
        "--keyfile",
        key,
        "create_token",
        "--token-key-type",
        "ed25519",
        "--out",
        file("token.txt"),
    });
    EXPECT_NE(readFile(file("token.txt")).find("[validator_token]\n"), std::string::npos);
    EXPECT_EQ(shownManifest(key).substr(0, 12), "Manifest #1 ");
    call({"--keyfile", key, "set_domain", "example.com"});
    auto const attest = call({"--keyfile", key, "attest_domain"}).out;
    EXPECT_NE(attest.find("attestation=\""), std::string::npos) << attest;

    // A key made elsewhere whose manifest in use has sequence 10
    std::string const migrated = file("migrated.json");
    call({"--keyfile", migrated, "--token-sequence", "10", "create_keys"});
    call({
        "--keyfile",
        migrated,
        "create_token",
        "--token-key-type",
        "ed25519",
        "--out",
        file("migrated-token.txt"),
    });
    EXPECT_EQ(shownManifest(migrated).substr(0, 13), "Manifest #11 ");

    // sign and verify with the token file
    auto const validators = makeValidators(2);
    auto const now = netClockNow();
    std::string const blob = file("unsigned.json");
    std::string const blob2 = file("unsigned2.json");
    writeFile(blob, unsignedListText(validators, 2026120401, now + 3600));
    writeFile(blob2, unsignedListText(validators, 2026120402, now + 3600));
    call({"sign_list", blob, "--token-file", file("token.txt"), "--out", file("signed.json")});
    call({
        "sign_list",
        blob,
        "--token-file",
        file("token.txt"),
        "--list-version",
        "2",
        "--out",
        file("signed-v2.json"),
    });
    call({
        "sign_list",
        blob2,
        "--token-file",
        file("token.txt"),
        "--list-version",
        "2",
        "--append",
        file("signed-v2.json"),
        "--out",
        file("signed-v2b.json"),
    });

    auto const master = loadKeyFile(key).publicKey();
    auto const roster = file("roster.json");
    writeFile(
        roster,
        R"({"sequence":1,"expiration":1,"validators":[)"
        R"({"validation_public_key":")" +
            strHex(required(deserializeManifest(base64Decode(validators[0].manifest))).masterKey) +
            R"("},)"
            R"({"validation_public_key":")" +
            strHex(required(deserializeManifest(base64Decode(validators[1].manifest))).masterKey) +
            R"("}]})");
    for (auto const& signedFile : {file("signed.json"), file("signed-v2b.json")})
    {
        auto const report = parseJson(runBinary(
                                          dir,
                                          {
                                              "verify_list",
                                              signedFile,
                                              "--validators",
                                              roster,
                                              "--expected-key",
                                              strHex(master),
                                          })
                                          .out);
        EXPECT_TRUE(report["ok"].asBool()) << report.toStyledString();
        EXPECT_TRUE(report["errors"].isArray());
        EXPECT_EQ(report["public_key"].asString(), strHex(master));
        EXPECT_TRUE(report["signing_key"].isString());
        EXPECT_TRUE(report["manifest_sequence"].isIntegral());
        EXPECT_TRUE(report["version"].isIntegral());
        for (auto const& b : report["blobs"])
        {
            EXPECT_TRUE(b["sequence"].isIntegral());
            EXPECT_EQ(b["validators"].asUInt(), 2u);
            EXPECT_TRUE(b["expiration"].isIntegral());
            EXPECT_FALSE(b["expired"].asBool());
        }
    }
    auto const wrongKey = runBinary(
        dir,
        {
            "verify_list",
            file("signed.json"),
            "--expected-key",
            strHex(derivePublicKey(KeyType::Ed25519, randomSecretKey())),
        });
    EXPECT_FALSE(parseJson(wrongKey.out)["ok"].asBool());

    // init with a hardware master and a hardware signing key
    auto const [hwMaster, hwMasterSecret] = randomKeyPair(KeyType::Ed25519);
    auto const [hwSigning, hwSigningSecret] = randomKeyPair(KeyType::Ed25519);
    std::string const hwKey = file("hw-key.json");
    call({"--keyfile", hwKey, "create_external", strHex(hwMaster)});
    EXPECT_EQ(
        parseJson(readFile(hwKey))["public_key"].asString(),
        toBase58(TokenType::NodePublic, hwMaster));
    // A hardware key's part: it signs the bytes the tool printed
    auto const hardware = [](PublicKey const& key, SecretKey const& secret) {
        return [=](std::string const& bytes) {
            return strHex(sign(key, secret, makeSlice(required(strUnHex(bytes)))));
        };
    };
    auto const signedCall = [&](std::vector<std::string> const& args,
                                std::vector<Answer> const& answers) {
        auto r = runBinary(dir, args, std::nullopt, answers);
        EXPECT_EQ(r.rc, EXIT_SUCCESS) << r.err;
        return r;
    };
    signedCall(
        {
            "--keyfile",
            hwKey,
            "create_token",
            "--signing-key",
            strHex(hwSigning),
            "--out",
            file("manifest.txt"),
        },
        {hardware(hwMaster, hwMasterSecret), hardware(hwSigning, hwSigningSecret)});
    auto const hwManifest =
        deserializeManifest(base64Decode(trimWhitespace(readFile(file("manifest.txt")))));
    ASSERT_TRUE(hwManifest);
    EXPECT_EQ(hwManifest->masterKey, hwMaster);
    EXPECT_EQ(hwManifest->signingKey, hwSigning);

    // sign with the hardware signing key
    signedCall(
        {
            "sign_list",
            blob,
            "--manifest-file",
            file("manifest.txt"),
            "--out",
            file("signed-hw.json"),
        },
        {hardware(hwSigning, hwSigningSecret)});
    auto const hwReport = parseJson(
        runBinary(dir, {"verify_list", file("signed-hw.json"), "--expected-key", strHex(hwMaster)})
            .out);
    EXPECT_TRUE(hwReport["ok"].asBool()) << hwReport.toStyledString();

    // init with a hardware master and a signing key the tool generates
    std::string const hwKey2 = file("hw-key2.json");
    call({"--keyfile", hwKey2, "create_external", strHex(hwMaster)});
    signedCall(
        {
            "--keyfile",
            hwKey2,
            "--token-key-type",
            "ed25519",
            "create_token",
            "--out",
            file("token2.txt"),
        },
        {hardware(hwMaster, hwMasterSecret)});
    EXPECT_NE(readFile(file("token2.txt")).find("[validator_token]\n"), std::string::npos);

    // revoke with the hardware master, and with no signature
    auto const unsignedRevoke = runBinary(dir, {"--keyfile", hwKey2, "revoke_keys"});
    EXPECT_EQ(unsignedRevoke.rc, EXIT_FAILURE);
    EXPECT_NE(unsignedRevoke.err.find("No signature given\n"), std::string::npos);
    signedCall(
        {"--keyfile", hwKey2, "revoke_keys", "--out", file("hw-revocation.txt")},
        {hardware(hwMaster, hwMasterSecret)});
    EXPECT_NE(
        readFile(file("hw-revocation.txt")).find("[validator_key_revocation]\n"),
        std::string::npos);

    // revoke
    call({"--keyfile", key, "revoke_keys", "--out", file("revocation.txt")});
    EXPECT_NE(
        readFile(file("revocation.txt")).find("[validator_key_revocation]\n"), std::string::npos);
}

}  // namespace xrpl::tools::test
