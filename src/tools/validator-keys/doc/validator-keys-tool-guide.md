# Validator Keys Tool Guide

This guide explains how to set up a validator so its public key does not have to
change if the xrpld config and/or server are compromised.

A validator uses a public/private key pair. The validator is identified by the
public key. The private key should be tightly controlled. It is used to:

- sign tokens authorizing an xrpld server to run as the validator identified
  by this public key.
- sign revocations indicating that the private key has been compromised and
  the validator public key should no longer be trusted.

Each new token invalidates all previous tokens for the validator public key.
The current token needs to be present in the xrpld config file.

Servers that trust the validator will adapt automatically when the token
changes.

## Validator Keys

When first setting up a validator, use the `validator-keys` tool to generate
its key pair:

```
  $ validator-keys create_keys
```

Sample output:

```
  Validator keys stored in /home/ubuntu/.xrpld/validator-keys.json
```

Without `--keyfile` the tool uses `~/.xrpld/validator-keys.json`. A key file
left at `~/.ripple/validator-keys.json` by an earlier version is still used
when `~/.xrpld/validator-keys.json` does not exist.

Create the key file on a local filesystem: it is written readable by its
owner only, and the tool refuses to create it on a filesystem without hard
links, such as FAT, exFAT or an SMB share without POSIX extensions.
Then copy it to a secure but recoverable location, such as an encrypted USB
flash drive. Do not modify its contents.

## Validator Token

After first creating the [validator keys](#validator-keys) or if the previous
token has been compromised, use the `validator-keys` tool to create a new
validator token:

```
  $ validator-keys create_token
```

Sample output:

```
  Update xrpld.cfg file with these values:

  # validator public key: nHUtNnLVx7odrz5dnfb2xpIgbEeJPbzJWfdicSkGyVw1eE5GpjQr

  [validator_token]
  <base64 token, in 72-character lines>
```

For a new validator, add the [validator_token] value to the xrpld config file.
For a pre-existing validator, replace the old [validator_token] value with the
newly generated one. A valid config file may only contain one [validator_token]
value. After the config is updated, restart xrpld.

There is a hard limit of 4,294,967,294 tokens that can be generated for a given
validator key pair.

## Key Revocation

If a validator private key is compromised, the key must be revoked permanently.
To revoke the validator key, use the `validator-keys` tool to generate a
revocation, which indicates to other servers that the key is no longer valid:

```
  $ validator-keys revoke_keys
```

Sample output:

```
  WARNING: This will revoke your validator keys!

  Update xrpld.cfg file with these values and restart xrpld:

  # validator public key: nHUtNnLVx7odrz5dnfb2xpIgbEeJPbzJWfdicSkGyVw1eE5GpjQr

  [validator_key_revocation]
  <base64 revocation, in 72-character lines>
```

Add the `[validator_key_revocation]` value to this validator's config and
restart xrpld. Rename the old key file and generate new [validator keys](#validator-keys) and
a corresponding [validator token](#validator-token).

## Signing

The `validator-keys` tool can be used to sign arbitrary data with the validator
key.

```
  $ validator-keys sign "your data to sign"
```

Sample output:

```
  B91B73536235BBA028D344B81DBCBECF19C1E0034AC21FB51C2351A138C9871162F3193D7C41A49FB7AABBC32BC2B116B1D5701807BE462D8800B5AEA4F0550D
```

## External Signing

The master key can live in a hardware signer instead of the key file. The tool
then produces the bytes to sign, the hardware signs them, and the tool
assembles the result.

One-time setup, with the hardware key's public key in base58 (`nHB...`), hex
(`ED...`) or base64:

```
  $ validator-keys create_external <public key>
```

The key file is written with `"secret_key": "external"`.

To create a token, print the bytes to sign, sign them externally, and pass the
hex or base64 signature back:

```
  $ validator-keys start_token
  $ validator-keys finish_token <signature>
```

The output is the same `[validator_token]` block `create_token` prints. A
revocation works the same way with `start_revoke_keys` and
`finish_revoke_keys <signature>`.

When the signing key is also held by the hardware, name it when starting the
token, in base58, hex or base64. The bytes are then signed twice, once by each
key, and the result is a manifest without a secret, printed as plain base64:
it is the manifest a [list publisher](#validator-list-publishers) passes to
`start_sign_list` and `finish_sign_list` with `--manifest-file`, so save it
with `--out manifest.txt`. It is not a `[validator_token]` and nothing in
`xrpld.cfg` takes it. Each token needs a new signing key: a server rejects a
manifest that names the signing key of the one it already holds. The key file
lists the signing keys of earlier manifests under `previous_signing_keys`, and
`start_token` refuses any of them.

```
  $ validator-keys start_token --signing-key <signing public key>
  $ validator-keys finish_token <master signature> <signing signature> --out manifest.txt
```

A secp256k1 signature from an external signer must be in the fully canonical
form a server accepts (a low `S` value in the DER encoding); the tool rejects
any other form. An ed25519 signature has one form.

`set_domain` on an external master key stores the domain for the next token
made with `start_token` and `finish_token`, and `attest_domain` then prints the
bytes of the attestation for the external signer; the hex signature is the
attestation.

For testing without a hardware signer, a second key file can stand in for it:

```
  $ validator-keys --keyfile other-keys.json sign_hex <bytes>
```

When the bytes are a manifest's signing data, `sign_hex` prints the manifest
fields it is about to sign before the signature: the master key, the signing
key (or `none (revocation)`), the sequence and the domain (or `none`).

## Validator List Publishers

A publisher's keys are a master key and a signing key bound to it by a
manifest, exactly like a validator's. The token `create_token` prints holds
that manifest and the signing key, so a publisher's setup is:

```
  $ validator-keys create_keys
  $ validator-keys create_token --token-key-type ed25519 --out publisher-token.txt
```

`--token-key-type ed25519` matches what hardware signers support; it is for a
publisher's signing key only, since xrpld loads secp256k1, dilithium, uov,
falcon, shrincs and sphincs tokens from `[validator_token]` and no other.
`--out` writes the token to a file readable only by its owner instead of
printing it.

On a network where the Quantum amendment is enabled, `create_keys --key-type
dilithium` makes a dilithium master key, and `--token-key-type dilithium` a
dilithium signing key. xrpld loads a dilithium token only with
`[validator_key_type]` set to `dilithium`, which also makes the node identity
dilithium. Before Quantum is enabled, peers refuse a dilithium node, its
manifest and a list signed by a dilithium key.

`--token-key-type uov` makes a uov signing key under a secp256k1, ed25519 or
uov master key; its token holds the 32 byte seed. xrpld loads a uov validator
token only with `[validator_ephemeral_key_type]` set to `uov`. Where the tool
makes or shows a uov signing key (`create_token`, `start_token`,
`finish_token`, `set_domain`, `show_manifest` and a token file), it prints the
key's 33 byte reference on a line of its own:

```
# uov signing key reference: F2<64 hex digits>
```

`create_keys --key-type uov` makes a uov master key, for a validator or a
publisher. A uov master key signs only for a uov signing key, so its tokens
are uov unless `--token-key-type` says otherwise, and any other type is
refused. A uov key has no base58 form. The key file holds `public_key`, the
46,593 byte key form in hex, `reference`, the 33 byte reference `F2` followed
by the SHA-512-half of the key form, and `secret_key`, the 32 byte seed in
hex. A server names the key by the reference: in `[validators]` and as a
list's `validation_public_key` for a validator, and in `[validator_list_keys]`
and as a list's `public_key` for a publisher. A list names a uov validator
master key without its manifest: a server reads a listed validator manifest
of at most 358 bytes, and a manifest with a uov key is larger.

Servers accept uov keys only where the QuantumUOV amendment is enabled.

On a network where the QuantumFalcon amendment is enabled, `create_keys
--key-type falcon` makes a falcon (Falcon-512) master key, and
`--token-key-type falcon` a falcon signing key under any master key. Under a
falcon master key a token's signing key is falcon unless `--token-key-type`
says otherwise. xrpld loads a falcon token only with `[validator_key_type]`
set to `falcon`, which also makes the node identity falcon. Before
QuantumFalcon is enabled, peers refuse a falcon node, its manifest and a list
signed by a falcon key.

`shrincs` (draft BIP SHRINCS/shrincs-bip f6ec72b) works the same way under the
QuantumShrincs amendment, with `[validator_key_type]` set to `shrincs`. A
SHRINCS key is 49 bytes: 0xF7 and the 48-byte SHRINCS key. A SHRINCS signature
is stateful (548 to 4619 bytes) when its signer holds the key's counter, else
stateless (5777 bytes). Two stateful signatures at one counter let anyone who
sees both forge, so:

- A token's signing key has a tree of depth 0: it signs only stateless, in
  xrpld, and has no counter. The token holds its 48-byte SHRINCS seed as 96
  hex characters, from which xrpld makes the key again.
- A shrincs master key has an unbalanced tree of depth 31: 32 stateful
  signatures. `create_keys` writes its counter file, named by the key, in
  the directory `--shrincs-state` names (default
  `~/.xrplf-alphanet/shrincs-state`, which it excludes from Time Machine),
  in the format xrpld-publisher uses. Each master signature (a manifest, a
  revocation, `sign`, `sign_hex`, an attestation) takes the next counter; the
  file is written and synced before the signature is made, and the directory
  is locked while it is made. With no counter file, one that fails its
  checksum, every counter used, or the lock held by another process, the
  master key signs stateless. The tool says which on stderr.
- A key held outside the tool, such as an xrpld-publisher key, keeps its own
  counter: `create_external`, `start_token`, `finish_token`, `start_sign_list`
  and `finish_sign_list` take its 49-byte key and its signatures of either
  path.
- Never back up, restore or copy the counter directory, and never sign with
  one master key on two machines.

On a network where the QuantumSphincs amendment is enabled, `create_keys
--key-type sphincs` makes a sphincs (SLH-DSA-SHA2-128s, FIPS 205) master key,
and `--token-key-type sphincs` a sphincs signing key under any master key.
Under a sphincs master key a token's signing key is sphincs unless
`--token-key-type` says otherwise. xrpld loads a sphincs token only with
`[validator_key_type]` set to `sphincs`; the node identity stays secp256k1.
A sphincs signature is 7856 bytes and takes about half a second to make, and a
validator signs each proposal and validation with its token's key;
`--token-key-type falcon` under a sphincs master key keeps the master key
SLH-DSA and signs faster. A list publisher signs once per list. Before
QuantumSphincs is enabled, peers refuse a sphincs manifest and a list signed
by a sphincs key. A sphincs key is stateless: it has no counter and does not
read `--shrincs-state`.

The manifest's sequence is `token_sequence` in the key file. A server keeps
the highest sequence it has seen for a master key, so a key migrated from
another tool must start `token_sequence` above the sequence of the manifest
currently published.

### Signing a list

The unsigned list is a JSON file with the fields a server reads:

```json
{
  "sequence": 2026091301,
  "expiration": 1000000000,
  "validators": [
    { "validation_public_key": "ED...", "manifest": "<base64 manifest>" }
  ]
}
```

`sequence` must rise with every published list, `expiration` and the optional
`effective` are seconds since the XRP Ledger epoch, and each validator's
`manifest` must belong to its `validation_public_key`. Whitespace is removed
and one space is placed after each `,` and `:` before signing.
The tool refuses to sign a list whose `expiration` is not after the time of
signing, since a server would take it as expired.

```
  $ validator-keys sign_list unsigned.json --token-file publisher-token.txt --out vl.json
```

`vl.json` is the version 1 document a server fetches: `blob`, `manifest`,
`public_key`, `signature`, `version`. Unlike a token, it is written readable
by everyone, since it is meant to be served. `--list-version 2` writes the
blob into `blobs_v2` instead, and `--append <existing.json>` adds it to a
version 2 document, which carries at most five blobs, so a list can be
published alongside the one it will replace. The appended list's `sequence`
must be above every blob's in the document, as a server ignores the rest.
Blobs whose `expiration` is not after the time of appending are dropped, as
a server ignores an expired blob and `verify_list` refuses a document holding
one; their sequences still count, and only the blobs kept count toward the five.
A server verifies every blob under the newest manifest it has seen, so a
document holding a blob under an older manifest is refused; after a key
rotation, sign its lists again with the new token, without `--append`.
`--out` may name the `--append` file: the document is replaced in one step
once the new one is complete.

When the signing key is held by a hardware signer, the list is signed in two
steps against the manifest from `finish_token`:

```
  $ validator-keys start_sign_list unsigned.json --manifest-file manifest.txt
  $ validator-keys finish_sign_list <signature> unsigned.json --manifest-file manifest.txt --out vl.json
```

### Checking a list

```
  $ validator-keys verify_list vl.json --validators unsigned.json --expected-key <master public key>
```

The checks are the ones a server makes before trusting the list: the manifest
deserializes, verifies, is no longer than a server accepts and names
`public_key`; each blob applies its own manifest, else the top-level one, and
the manifest in use is the first applied until one with a higher sequence
replaces it; every blob's signature verifies under that manifest's signing
key; every blob parses as a server parses it; none has expired; and each
blob's `sequence` is above the one before it. A blob whose `effective` time is
still to come is reported with `"pending": true` and does not fail the check.

Some checks are stricter than a server's, so a list that passes is accepted
everywhere: `validators` must not be empty, every validator entry must parse,
no `validation_public_key` may appear twice, every validator manifest must
verify, and in a version 2 list
every blob must verify, not only the best one. `--validators` requires every
blob to list exactly the keys in the unsigned list, and `--expected-key`
requires the master key to be the one given. The result is printed as JSON and
the exit code is 0 only if every check passed.
