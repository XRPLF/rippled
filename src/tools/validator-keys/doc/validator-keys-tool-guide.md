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

The master key is ed25519; `--key-type secp256k1` makes a secp256k1 one, and
`--key-type falcon` a Falcon-512 one, and `--key-type sphincs` a
SLH-DSA-SHA2-128s (FIPS 205) one.

Sample output:

```
  Validator keys stored in /home/ubuntu/.xrpld/validator-keys.json
```

Without `--keyfile` the tool uses `~/.xrpld/validator-keys.json`. A key file
left at `~/.ripple/validator-keys.json` by an earlier version is still used
when `~/.xrpld/validator-keys.json` does not exist.

The tool writes the key file readable by its owner only, and makes a missing
directory for it that only its owner can open. A new key file is put in place
with a hard link, so the tool cannot create one on a filesystem that has none,
such as FAT or exFAT. Such a filesystem keeps no file modes either, so a key
file copied there loses that restriction.
Copy the key file to a secure but recoverable location, such as an encrypted USB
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
  Update xrpld.cfg file with these values and restart xrpld:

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

## Domain

A validator can name the domain that runs it. The domain goes into the
manifest, so setting it makes a new token:

```
  $ validator-keys set_domain example.com
```

The output is the attestation for the domain's `xrp-ledger.toml` file and the
new `[validator_token]` for `xrpld.cfg`. `clear_domain` removes the domain the
same way, and `attest_domain` prints the attestation again.

## Showing the Manifest

```
  $ validator-keys show_manifest [hex|base64]
```

prints the last manifest the key file made, with its sequence, as base64 (the
default) or hex. After a revocation it is the revocation, whose sequence is 4294967295.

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

The master key can live in a hardware signer instead of the key file. A
command that needs the key's signature then prints the bytes to sign as one
line of hex, waits for the signature on its standard input, as hex or base64,
and writes its result. Nothing is saved until the signature verifies, so a run
that fails changes nothing.

One-time setup, with the hardware key's public key in base58 (`nHB...`), hex
(`ED...`) or base64:

```
  $ validator-keys create_external <public key>
```

The key file is written with `"secret_key": "external"`. To create a token:

```
  $ validator-keys create_token
  4D414E00...
  Sign the bytes above with the master key and enter the signature, as hex or base64:
```

Sign the bytes with the hardware, enter the signature, and the tool prints the
same `[validator_token]` block as for a key file that holds the secret.
`revoke_keys` asks for the signature the same way.

When the signing key is also held by the hardware, name it, in base58, hex or
base64. The tool then asks for two signatures over the same bytes, the master
key's first and the signing key's second (only the second when the key file
holds the master secret), and the result is a manifest without a secret,
printed as plain base64: it is the manifest a
[list publisher](#validator-list-publishers) passes to `sign_list` with
`--manifest-file`, so save it with `--out manifest.txt`. It is not a
`[validator_token]` and nothing in `xrpld.cfg` takes it. Each token needs a
new signing key: a server rejects a manifest that names the signing key of
the one it already holds, and the tool refuses that key.

```
  $ validator-keys create_token --signing-key <signing public key> --out manifest.txt
```

A secp256k1 signature from an external signer must be in the fully canonical
form a server accepts (a low `S` value in the DER encoding); the tool rejects
any other form. An ed25519 signature has one form.

`set_domain`, `clear_domain`, `attest_domain` and `sign` need the master
secret, so they refuse a key file made with `create_external`.

## Validator List Publishers

A publisher's keys are a master key and a signing key bound to it by a
manifest, exactly like a validator's. The token `create_token` prints holds
that manifest and the signing key, so a publisher's setup is:

```
  $ validator-keys create_keys
  $ validator-keys create_token --token-key-type ed25519 --out publisher-token.txt
```

`--token-key-type ed25519` matches what hardware signers support; it is for a
publisher's signing key only, since xrpld loads secp256k1, falcon and sphincs tokens
from `[validator_token]` and no other. `--out` writes the token to a file
readable only by its owner instead of printing it.

On a network where the QuantumFalcon amendment is enabled, `create_keys
--key-type falcon` makes a falcon master key. Under a falcon master key a
token's signing key is falcon unless `--token-key-type` says otherwise, and
`--token-key-type falcon` gives a falcon signing key under any master key.
xrpld loads a falcon token only with `[validator_key_type]` set to `falcon`.
Before QuantumFalcon is enabled, servers refuse a falcon key.

`sphincs` works the same way under the QuantumSphincs amendment: under a
sphincs master key a token's signing key is sphincs unless `--token-key-type`
says otherwise, and xrpld loads a sphincs token only with
`[validator_key_type]` set to `sphincs`. A sphincs signature is 7856 bytes and
takes about half a second to make, and a validator signs each proposal and
validation with its token's key; `--token-key-type falcon` under a sphincs
master key keeps the master key SLH-DSA and signs faster. A list publisher
signs once per list, so a sphincs publisher key has no such cost.

Each token's manifest has the next sequence after `token_sequence` in the key
file. A server keeps the highest sequence it has seen for a master key, so a
key that already has a manifest in use, made by another tool or held in
hardware, starts from that manifest's sequence:

```
  $ validator-keys create_external <public key> --token-sequence <sequence in use>
```

`create_keys` takes the option too. The first token then has the next
sequence.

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
`manifest` must belong to its `validation_public_key`. The tool signs the
list as one line of JSON with its keys in sorted order, so the layout and
comments of the file do not reach the blob.
A list that names a validator twice is refused, since a server would count
the publisher twice toward that validator's listing.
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

When the signing key is held by a hardware signer, name the manifest that
delegates to it in place of a token. The tool prints the list's bytes, waits
for that key's signature and writes the list:

```
  $ validator-keys sign_list unsigned.json --manifest-file manifest.txt --out vl.json
```

### Checking a list

```
  $ validator-keys verify_list vl.json --validators unsigned.json --expected-key <master public key>
```

The checks are the ones a server makes before trusting the list: the manifest
deserializes, verifies, is no longer than a server accepts and names
`public_key`; each blob applies its own manifest, else the top-level one, and
every blob's signature verifies under the newest manifest the blobs apply,
since a server verifies under the newest manifest it holds, so the first blob
must apply that manifest and no other manifest may have its sequence;
every blob parses as a server parses it; none has expired; and each
blob's `sequence` is above the one before it. A blob whose `effective` time is
still to come does not fail the check; its `effective` time is in the report.

Some checks are stricter than a server's, so a list that passes is accepted
everywhere: `validators` must not be empty, every validator entry must parse,
every validator manifest must verify, and in a version 2 list
every blob must verify, not only the best one. `--validators` requires every
blob to list exactly the keys in the unsigned list, and `--expected-key`
requires the master key to be the one given. The result is printed as JSON and
the exit code is 0 only if every check passed.

## Exit Codes

Every command exits with 0 when it succeeds and with 1 when it fails, which
includes a `verify_list` report with a failed check. A command line the tool
refuses before it runs a command exits with 2: an unknown command or option, a
wrong number of arguments, an option the command does not take, an option
value that does not parse, no command at all, or a command that uses the key
file with no `--keyfile` while `HOME` is not set.
