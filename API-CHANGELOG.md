# API Changelog

This changelog is intended to list all updates to the [public API methods](https://xrpl.org/public-api-methods.html).

For info about how [API versioning](https://xrpl.org/request-formatting.html#api-versioning) works, including examples, please view the [XLS-22d spec](https://github.com/XRPLF/XRPL-Standards/discussions/54). For details about the implementation of API versioning, view the [implementation PR](https://github.com/XRPLF/rippled/pull/3155). API versioning ensures existing integrations and users continue to receive existing behavior, while those that request a higher API version will experience new behavior.

The API version controls the API behavior you see. This includes what properties you see in responses, what parameters you're permitted to send in requests, and so on. You specify the API version in each of your requests. When a breaking change is introduced to the `xrpld` API, a new version is released. To avoid breaking your code, you should set (or increase) your version when you're ready to upgrade.

The [commandline](https://xrpl.org/docs/references/http-websocket-apis/api-conventions/request-formatting/#commandline-format) always uses the latest API version. The command line is intended for ad-hoc usage by humans, not programs or automated scripts. The command line is not meant for use in production code.

For a log of breaking changes, see the **API Version [number]** headings. In general, breaking changes are associated with a particular API Version number. For non-breaking changes, scroll to the **XRP Ledger version [x.y.z]** headings. Non-breaking changes are associated with a particular XRP Ledger (`xrpld`) release.

## API Version 3 (Beta)

API version 3 is currently a beta API. It requires enabling `[beta_rpc_api]` in the xrpld configuration to use. See [API-VERSION-3.md](API-VERSION-3.md) for the full list of changes in API version 3.

## API Version 2

API version 2 is available in `xrpld` version 2.0.0 and later. See [API-VERSION-2.md](API-VERSION-2.md) for the full list of changes in API version 2.

## API Version 1

This version is supported by all `xrpld` versions. For WebSocket and HTTP JSON-RPC requests, it is currently the default API version used when no `api_version` is specified.

## XRP Ledger server version 3.6.0

Version 3.6.0 is not yet released.

### Additions in 3.6.0

- `submit`: Accepts a `manifest` parameter, the hex-encoded serialized validator manifest. The server builds the unsigned `SetManifest` transaction for it, with the canonical `Fee` and the `Sequence` of the account, and submits it. The transaction does not consume the `Sequence`. Returns `notEnabled` while the `OnChainManifests` amendment is not enabled. Returns `invalidParams` when the request also has `tx_blob`, when `manifest` is not hex, or when the manifest does not parse or verify or has no canonical `Fee`. ([#8835](https://github.com/XRPLF/rippled/pull/8835))
- `ledger_entry`: Accepts `manifest_entry`, either the index of the entry as a hex string, or an object with `public_key`: the master key or the current signing key of the manifest, as a node public key in base58 or in hex. Returns the `Manifest` entry that `SetManifest` wrote; it holds the fields of the signed manifest (`PublicKey`, `SigningPubKey`, `Sequence`, `Domain`, `MasterSignature`, `Signature`), from which a server rebuilds and verifies the manifest. ([#8835](https://github.com/XRPLF/rippled/pull/8835))
- New transaction results of `SetManifest`: `telMANIFEST_FEE_MISMATCH` (the `Fee` is not the fixed fee for this server's open ledger, or the `Sequence` is not the sequence of the account in this server's open ledger), `tefPAST_MANIFEST_SEQ`, `tefREVOKED_MANIFEST`, `tefMANIFEST_KEY_IN_USE`, `terINSUF_RESERVE` (the account cannot hold the owner reserve of the `Manifest` entries that its first manifest adds). ([#8835](https://github.com/XRPLF/rippled/pull/8835))
- `account_objects`: Lists the `Manifest` entries of an account. With `deletion_blockers_only`, the response includes only the `Manifest` entry of a revocation: an account whose manifest is a revocation cannot be deleted. ([#8835](https://github.com/XRPLF/rippled/pull/8835))
- `ledger_entry`: Accepts `published_key`, the key id of a UOV public key (an address or 40 hex digits) or its 21-byte account reference in hex, and returns the key's `PublishedKey` entry. A `PublicKeySet` transaction publishes the entry under the `QuantumUOV` amendment.
- `submit`, `submit_multisigned`: Under the `QuantumUOV` amendment, a transaction may be signed by a published UOV key: its `SigningPubKey` (and that of a `Signers` entry, a `BatchSigners` entry, `SponsorSignature` or `CounterpartySignature`) is the 21-byte account reference `F1` followed by the key id.
- `submit`, `submit_multisigned`: A reference to a key with no `PublishedKey` entry returns `terNO_PUBLISHED_KEY`.
- `submit`, `submit_multisigned`: The 46,593-byte UOV key form is not accepted as a `SigningPubKey`.
- `manifest`: For a validator whose ephemeral key is a UOV key, `details.ephemeral_key` is the 33-byte validator reference (`F2` followed by SHA-512-half of the key form) in hex, since a UOV key has no Base58 form.
- `validators`: A validator signing key that is a UOV key is given as its 33-byte validator reference in hex in `signing_keys`.
- `validator_info`: A validator signing key that is a UOV key is given as its 33-byte validator reference in hex in `ephemeral_key`.
- `consensus_info`: A validator signing key that is a UOV key is given as its 33-byte validator reference in hex in `peer_positions[].peer_id`.
- `subscribe`: A validator signing key that is a UOV key is given as its 33-byte validator reference in hex in the `signing_key` of the `manifests` stream and in the `validation_public_key` of the `validations` stream.
- `validators`: For a validator list publisher whose master key is a UOV key, `publisher_lists[].pubkey_publisher` is its 33-byte reference (`F2` followed by SHA-512-half of the key form) in hex, the value `[validator_list_keys]` takes.
- The peer port serves the validator list of a publisher whose master key is a UOV key at `/vl/<reference>`.
- `manifest`: Under the `QuantumUOV` amendment a validator's master key may be a UOV key, named by its 33-byte validator reference in hex (66 characters). `manifest` takes it as `public_key` and returns it as `details.master_key`. The Base58 form of a reference is refused as `public_key`.
- `validators`: Gives a validator's UOV master key as its 33-byte validator reference in hex in `local_static_keys`, `trusted_validator_keys`, `publisher_lists[].list`, `signing_keys` and `NegativeUNL`.
- `validator_info`: Gives a validator's UOV master key as its 33-byte validator reference in hex in `master_key`.
- `unl_list`, `server_info`: Give a validator's UOV master key as its 33-byte validator reference in hex in `pubkey_validator`.
- `subscribe`: The `manifests` and `validations` streams give a validator's UOV master key as its 33-byte validator reference in hex in `master_key`.
- `wallet_propose`, `validation_create`, `sign`, `sign_for`, `submit`: Accept `key_type` `uov`. The fields of a UOV key are hex. The 32-byte seed is SHA-512-half of the family seed.
- `wallet_propose`: For `key_type` `uov`, returns the 21-byte account reference (`F1` followed by the key id) as `public_key` and `public_key_hex`, the key id as `account_id`, and the 46,593-byte key form, which `PublicKeySet` publishes, as `key_form`.
- `validation_create`: For `key_type` `uov`, returns the 33-byte validator reference as `validation_public_key`, the 32-byte seed as `validation_private_key` and the key form as `key_form`.
- `sign`, `sign_for`, `submit`: For `key_type` `uov`, write the account reference as the `SigningPubKey` and read no ledger entry for it.
- `channel_authorize`: Returns `badKeyType` (`invalidParams` in API version 1) for `key_type` `uov`, since a payment channel takes no UOV key.
- `channel_verify`: Returns `publicMalformed` for a UOV reference.
- `sign`, `sign_for`, `submit`: Return `notEnabled` for `key_type` `uov` while the `QuantumUOV` amendment is not enabled.
- `validation_create`: Returns `key_type` in every reply, and returns `badKeyType` for a `key_type` other than `secp256k1` or `uov`.
- `ledger_entry`: The `Manifest` entry of a manifest with a UOV key holds the 33-byte validator reference of that key in `PublicKey` or `SigningPubKey`, and its 46,593-byte key form in `MasterKeyForm` or `SigningKeyForm`. The two key-form fields are not copied into transaction metadata.

### Bugfixes in 3.6.0

- `log_level`: The `severity` and `partition` parameters now return `invalidParams` when supplied with non-string values, instead of causing an internal error. ([#7595](https://github.com/XRPLF/rippled/pull/7595))

## XRP Ledger server version 3.5.0

Version 3.5.0 is not yet released.

### Breaking changes in 3.5.0

- The `XChainBridge` amendment and its ledger entries and transactions are removed. `XChainBridge` and `fixXChainRewardRounding` are now obsolete and can no longer be voted for; neither was ever enabled on Mainnet. `ledger_entry` no longer accepts `bridge`, `xchain_owned_claim_id`, or `xchain_owned_create_account_claim_id`; `account_objects` no longer accepts those values in `type`; and `server_definitions` no longer lists the removed ledger entry types, transaction types, fields, and the `XChainBridge` serialized type.
- `subscribe` (`ledger` stream): The deprecated `fee_ref` field has been removed unconditionally from both the `subscribe` response and the `ledgerClosed` stream messages. It was previously only omitted when the `XRPFees` amendment was enabled; that amendment has now been retired, so the field is never returned. This applies to all API versions.

### Behavior changes in 3.5.0

These apply to every API version. Clients must follow `marker` to get complete results, passing it back unchanged. To page consistently, request a validated ledger and pass its `ledger_index` or `ledger_hash` back with each `marker`: on `current` or `validated`, a page can skip entries added since the last one, and a `marker` whose entry has since been deleted returns `invalidParams`. Both commands now report a medium resource cost, or a heavy one for a request that inspects more than 400 owner directory entries, instead of the reference cost.

- `account_currencies`: Added `limit` and `marker` (request) and `limit`/`marker` (response), matching `account_lines`. `limit` (default 10,000; at most 10,000 except for an admin or unlimited role) counts owner directory entries, not currencies, so a page can hold zero to `limit` currencies and a currency can repeat across pages; follow `marker` until a response has none and merge the pages. A `limit` or `marker` that is not valid, including a `marker` whose page hint does not name the page holding its entry, returns `invalidParams`; both fields were ignored before. A request without `limit` on an account with more than 400 entries is now charged heavy.
- `noripple_check`: Added the `marker` request field and `limit`/`marker` response fields, matching `account_lines`. A request inspects at most 10,000 owner directory entries, whether or not they are problems. A response cut short by that cap or by `limit` carries a `marker`, so one without a `marker` means no problems remain. The account-level default ripple problem is reported only on the first page. With `transactions`, each page numbers its suggested transactions from the account's current `Sequence`, so later pages' numbers overlap earlier pages' until those are submitted. A `marker` that is not a string, does not parse, or whose page hint does not name the page holding its entry returns `invalidParams`.

### Additions in 3.5.0

- Added the `[disabled_public_rpcs]` config option, a list of methods, one per line, that the server does not run for non-admin users. A non-admin request for a listed method returns a `notSupported` error. If any line is not the name of a method, the server logs all such lines and does not start.
- `subscribe`, `unsubscribe`: Added an optional `mpt_issuances` request field, an array of MPT issuance IDs (hex strings). Subscribers receive the same `transaction` message as the `transactions` stream for each validated transaction whose metadata affects a subscribed issuance. MPT issuance subscriptions count toward the per-connection subscription limit. An empty array, a non-array value, or an invalid ID returns `invalidParams`. ([#5671](https://github.com/XRPLF/rippled/pull/5671))
- `ledger_entry`: Add full support for checks, NFT offers, payment channels, and signer lists. ([#6319](https://github.com/XRPLF/rippled/pull/6319))
- `subscribe`: Requests are now bounded per connection. A connection can hold at most `max_subscriptions_per_connection` (default 100,000, configurable) subscriptions across `accounts`, `accounts_proposed`, `account_history_tx_stream`, `books` and `mpt_issuances`; one request can render at most 100 order book snapshots; and a `books` array with more entries than those two limits could use is rejected. Exceeding any of these returns `invalidParams`.

### Bugfixes in 3.5.0

- `channel_authorize`: The `channel_id` field now returns an `invalidParams` error if the value is not a string. [#7582](https://github.com/XRPLF/rippled/pull/7582)
- `channel_verify`: The `channel_id` and `signature` fields now return an `invalidParams` error if the value is not a string. [#7582](https://github.com/XRPLF/rippled/pull/7582)
- `account_currencies`, `account_nfts`, `account_offers`: A request with more than one problem may now report a different one of them. An invalid `ledger_hash` or `ledger_index` is reported before an invalid or missing `account`. An invalid `limit` or `marker` is reported before `lgrNotFound` or `actNotFound`, and for `account_offers` also before `actMalformed`. A request with a single problem returns the same error as before. [#8561](https://github.com/XRPLF/rippled/pull/8561)
- `deposit_authorized`: A `credentials` entry that is all zeros (for example `"0"` or 64 `0` characters) now returns a `badCredentials` error instead of looking up a credential that can never exist.
- `account_info`, `account_lines`, `account_channels`: A request with more than one problem may now report a different one of them. An invalid `ledger_hash` or `ledger_index` is reported before a missing or invalid `account`, or `ident` for `account_info`. For `account_lines`, a `peer` that is not a string, or an invalid `limit` or `marker`, is reported before `lgrNotFound`, `actNotFound` or a malformed `account`, and an invalid `limit` or `marker` also before a malformed `peer`. For `account_channels`, a malformed `account` is reported before `lgrNotFound`, and an invalid `destination_account`, `limit` or `marker` before `lgrNotFound` or `actNotFound`. A request with a single problem returns the same error as before. [#8573](https://github.com/XRPLF/rippled/pull/8573)
- `deposit_authorized`, `nft_buy_offers`, `nft_sell_offers`: A request with more than one problem may now report a different one of them. An invalid `ledger_hash` or `ledger_index` is reported before a missing or invalid `source_account`, `destination_account` or `nft_id`, and for `nft_buy_offers` / `nft_sell_offers` also before an invalid `limit`. For `deposit_authorized`, an invalid `credentials` array is reported before `lgrNotFound`, `srcActNotFound`, `dstActNotFound` or `badCredentials`. For `nft_buy_offers` and `nft_sell_offers`, an invalid `marker` is reported before `lgrNotFound` or `objectNotFound`. A request with a single problem returns the same error as before. [#8613](https://github.com/XRPLF/rippled/pull/8613)
- `nft_buy_offers`, `nft_sell_offers`: An `nft_id` that is an array or an object now returns an `invalidParams` error instead of an `internal` error. [#8613](https://github.com/XRPLF/rippled/pull/8613)
- `wallet_propose`, `validation_create`, `sign`, `sign_for`, `submit`, `channel_authorize`: Fixed restoring keys from RFC-1751 mnemonics that contain the word `YOU`. When called without `passphrase` or `secret`, `wallet_propose` and `validation_create` generate a random seed and also return it as a 12-word RFC-1751 mnemonic (`master_key` or `validation_key`); about 1 in 170 of these contain `YOU`. Previously, passing such a mnemonic back as `passphrase` or `secret` did not decode it: the server treated it as an ordinary passphrase and, without any error, derived a different seed, so restoring from the mnemonic gave the wrong account or validator key. It now restores the original seed. Ordinary passphrases are not affected; only input that is a valid RFC-1751 mnemonic containing `YOU` now gives a different result. In the rare case that you passed such a mnemonic to an earlier version and funded the account it produced, that account remains accessible with its `master_seed` or `master_seed_hex`, but, starting with this version of xrpld, no longer with the mnemonic.
- WebSocket: A request larger than 1,000,000 bytes is now refused by the transport, which closes the connection with code 1009 rather than sending an error reply.
- WebSocket: A request within the size limit that is not valid JSON, or is not a JSON object, still receives a `jsonInvalid` error, but its `value` field now echoes at most the first 256 bytes of the request instead of all of it. Such a request is also charged against the sender's resource balance, so a client sending them repeatedly is now disconnected with close code 1008.
- `subscribe`, `unsubscribe`: In a `books` entry, the `currency` and `mpt_issuance_id` fields of `taker_pays` and `taker_gets` now return `srcCurMalformed` (for `taker_pays`) or `dstAmtMalformed` (for `taker_gets`) if the value is not a string.
- `subscribe`, `unsubscribe`: A request that names accounts in `accounts` or `accounts_proposed`, or MPT issuances in `mpt_issuances`, is now charged against the client's resource limit in proportion to the number of entries named, instead of at a flat rate. Clients that repeatedly send very large lists may receive a load warning or be disconnected sooner. Admin connections are not affected.
- JSON-RPC over HTTP: A `method: "batch"` request may hold at most 100 entries, for admin connections too; a larger one is refused with HTTP 400 `Batch has too many entries` before any entry is processed. A batch now stops at the first entry the client is too loaded to serve, so its reply can hold fewer entries than the request. A request rejected before it is processed, such as a body that does not parse, a malformed batch, a batch entry that is not an object, or a request or batch entry naming an invalid `api_version`, is now charged against the client's resource balance. The last two changes do not affect admin connections.
- `sign_for`: When `signature_target` is set, the target object no longer contains an empty `SigningPubKey`; the field is now absent. Once the `fixCleanup3_5_0` amendment is enabled, a multi-signed `SponsorSignature`, `CounterpartySignature` or `BatchSigner` with a present but empty `SigningPubKey` is rejected with `temBAD_SIGNATURE`, so clients that build these objects themselves must omit the field. `simulate` returns the same error for these objects, and no longer fills an empty `SigningPubKey` into a `SponsorSignature` that has `Signers`.
- `sign`, `sign_for`: With `signature_target`, the `alreadySingleSig` and `alreadyMultisig` checks look at the target object, not the top-level signature. The signature goes into the target object, so a top-level signature does not conflict with it.
- `owner_info`: This deprecated method is now admin-only. Non-admin requests are rejected the same way as for other admin-only methods. Use `account_objects` instead.
- `feature`: The admin-only `vetoed` field now returns `invalidParams` unless its value is a boolean. [#7583](https://github.com/XRPLF/rippled/pull/7583)
- `submit_multisigned`, `sign`, `sign_for`: The `fail_hard` field now returns an `invalidParams` error if the value is not a boolean, matching `submit`. Previously a non-boolean value was coerced, so for example `"false"` enabled fail_hard.

## XRP Ledger server version 3.4.0

Version 3.4.0 is not yet released. These changes are available in the 3.4.0 beta releases.

### Additions in 3.4.0

- `ledger`: `nftoken_id`, `nftoken_ids`, and `offer_id` are now included in transaction metadata when transactions are expanded (`expand`, or admin-only `full`), matching the `tx`, `account_tx`, and `subscribe` (`transactions` stream) responses. ([#5706](https://github.com/XRPLF/rippled/pull/5706))

### Bugfixes in 3.4.0

- `sign`, `sign_for`, `submit`: `signature_target` now returns `invalidParams` unless it names `CounterpartySignature` or `SponsorSignature`. It previously accepted any inner object field, such as `Book` or `NFToken`, and signed into it.
- `sign`, `sign_for`, `submit`, `submit_multisigned`: With `fixCleanup3_4_0` enabled, a signature in `CounterpartySignature` or `SponsorSignature` covers a different prefix than the transaction's own signature, so a signature can no longer be moved from one of those roles into another. Clients that build these signatures themselves must use the new prefixes: `CPT` and `CPM` (single- and multi-signing) for `CounterpartySignature`, and `SPN` and `SPM` for `SponsorSignature`.
- `get_aggregate_price`: Duplicate entries in the `oracles` request array are now ignored. [#6586](https://github.com/XRPLF/rippled/pull/6586)
- `vault_info`: Errors now identify what the request got wrong instead of reporting every failure as the unregistered token `malformedRequest`, and the `error`, `error_code` and `error_message` fields now agree with each other. An invalid `vault_id` or `seq` returns `invalidParams`, an invalid `owner` returns `actMalformed`, and a request that mixes `vault_id` with `owner`/`seq` or supplies neither returns `invalidParams` with a message naming the accepted combinations. [#8015](https://github.com/XRPLF/rippled/pull/8015)
- `vault_info`: A well-formed all-zero `vault_id` now returns `entryNotFound` instead of being rejected as malformed, and `entryNotFound` responses now include `error_code` and `error_message`. Clients that request `ripplerpc` 3.0 or above therefore receive HTTP 400 with that error rather than HTTP 200. [#8015](https://github.com/XRPLF/rippled/pull/8015)
- `vault_info`: `vault_id` and `owner` must now be strings, matching how `ledger_entry` reads the same fields. An object or an array in either field previously produced an internal error, and a number was silently converted to its decimal text; `vault_id` now returns `invalidParams` and `owner` returns `actMalformed`. [#8015](https://github.com/XRPLF/rippled/pull/8015)
- `gateway_balances`: The `account` and `ident` fields now return an `invalidParams` error if the value is not a string, instead of an `internal` error. [#7655](https://github.com/XRPLF/rippled/pull/7655)
- `account_lines`: The `peer` field now returns an error if the value is not a string. [#7728](https://github.com/XRPLF/rippled/pull/7728)
- `ledger`: `delivered_amount` is now included in the metadata of successful `AccountDelete` transactions when transactions are expanded (`expand`, or admin-only `full`). Previously it was only added for `Payment` and `CheckCash`, which made `ledger` inconsistent with `tx` and `account_tx`. [#5706](https://github.com/XRPLF/rippled/pull/5706)
- `noripple_check`: The `transactions` field is no longer included in error responses; it is still returned (possibly as an empty array) whenever `transactions` is `true` and the request succeeds. A malformed `account` is now rejected before the ledger is looked up, so that error response no longer carries the `ledger_hash`, `ledger_index`, and `validated` fields ([#6303](https://github.com/XRPLF/rippled/pull/6303)).
- `transaction_entry`: An object or an array in `tx_hash` now returns `malformedRequest`, like any other value that is not a hex hash, instead of an `internal` error.

## XRP Ledger server version 3.3.0

[Version 3.3.0](https://github.com/XRPLF/rippled/releases/tag/3.3.0) was released on Aug 6, 2026.

### Additions in 3.3.0

- `account_tx`: Added an optional `delegate` request object to filter delegated transactions. The object requires `delegate_filter`, which must be either `actor` for transactions owned by the requested account but signed by another account, or `authorizer` for transactions signed by the requested account on behalf of another account. The optional `counter_party` account narrows the results to a specific signer/delegate for `actor` or a specific owner/delegator for `authorizer`. Malformed `delegate`, `delegate_filter`, and `counter_party` values return standard invalid field errors, and invalid account IDs return `actMalformed`. When paginating delegate-filtered queries, a marker from a delegate-filtered query includes a `delegate` flag and is only valid for follow-up requests that also supply `delegate` (mixing marker conventions returns `invalidParams`). Because filtering is applied after the ledger scan, a page may contain fewer results than `limit` (possibly zero) while still returning a marker, so callers must continue until no marker is present. ([#6126](https://github.com/XRPLF/rippled/pull/6126))

## XRP Ledger server version 3.2.1

[Version 3.2.1](https://github.com/XRPLF/rippled/releases/tag/3.2.1) was released on Aug 1, 2026.

This release contains bug fixes only and no API changes.

## XRP Ledger server version 3.2.0

[Version 3.2.0](https://github.com/XRPLF/rippled/releases/tag/3.2.0) was released on Jun 16, 2026.

### Additions in 3.2.0

- `ledger_entry`, `account_objects`: The `Delegate` ledger entry now includes an optional `DestinationNode` field, which stores the index into the authorized account's owner directory. This field is present on entries created after bidirectional directory tracking was introduced and may appear in RPC responses for those entries. ([#6681](https://github.com/XRPLF/rippled/pull/6681))
- `server_definitions`: Added the following new sections to the response ([#6321](https://github.com/XRPLF/rippled/pull/6321)):
  - `TRANSACTION_FORMATS`: Describes the fields and their optionality for each transaction type, including common fields shared across all transactions.
  - `LEDGER_ENTRY_FORMATS`: Describes the fields and their optionality for each ledger entry type, including common fields shared across all ledger entries.
  - `TRANSACTION_FLAGS`: Maps transaction type names to their supported flags and flag values.
  - `LEDGER_ENTRY_FLAGS`: Maps ledger entry type names to their flags and flag values.
  - `ACCOUNT_SET_FLAGS`: Maps AccountSet flag names (asf flags) to their numeric values.

### Bugfixes in 3.2.0

- Peer Crawler: The `port` field in `overlay.active[]` now consistently returns an integer instead of a string for outbound peers. [#6318](https://github.com/XRPLF/rippled/pull/6318)
- `ping`: The `ip` field is no longer returned as an empty string for proxied connections without a forwarded-for header. It is now omitted, consistent with the behavior for identified connections. [#6730](https://github.com/XRPLF/rippled/pull/6730)
- gRPC `GetLedgerDiff`: Fixed error message that incorrectly said "base ledger not validated" when the desired ledger was not validated. [#6730](https://github.com/XRPLF/rippled/pull/6730)
- `account_channels`: The `destination_account` field now returns an error if the value is not a string. [#6529](https://github.com/XRPLF/rippled/pull/6529)
- `subscribe`: The `taker` field in the `books` array now returns an error if the value is not a string. [#6529](https://github.com/XRPLF/rippled/pull/6529)
- `account_info`: The `urlgravatar` field now uses HTTPS instead of HTTP. [#6529](https://github.com/XRPLF/rippled/pull/6529)
- `ledger`: The `full`, `accounts`, `transactions`, `expand`, `binary`, `owner_funds`, and `queue` fields now return an error if the value is not a boolean. [#6529](https://github.com/XRPLF/rippled/pull/6529)
- `ledger_data`: The `binary` field now returns an error if the value is not a boolean. [#6529](https://github.com/XRPLF/rippled/pull/6529)
- `submit`: The `fail_hard` field now returns an error if the value is not a boolean. [#6529](https://github.com/XRPLF/rippled/pull/6529)
- `subscribe`: The `taker` field in the `books` array now returns `actMalformed` instead of `badIssuer` if the value is not a valid account. [#6529](https://github.com/XRPLF/rippled/pull/6529)
- Fixed a bug in `Forwarded` HTTP header parsing where the extracted IP address could be incorrect when no comma or semicolon delimiter follows the address. This could cause the server to misidentify a client's IP address when operating behind a reverse proxy. [#6529](https://github.com/XRPLF/rippled/pull/6529)

## XRP Ledger server version 3.1.3

[Version 3.1.3](https://github.com/XRPLF/rippled/releases/tag/3.1.3) was released on May 8, 2026.

This release contains bug fixes only and no API changes.

## XRP Ledger server version 3.1.2

[Version 3.1.2](https://github.com/XRPLF/rippled/releases/tag/3.1.2) was released on Mar 12, 2026.

This release contains bug fixes only and no API changes.

## XRP Ledger server version 3.1.1

[Version 3.1.1](https://github.com/XRPLF/rippled/releases/tag/3.1.1) was released on Feb 23, 2026.

This release contains bug fixes only and no API changes.

## XRP Ledger server version 3.1.0

[Version 3.1.0](https://github.com/XRPLF/rippled/releases/tag/3.1.0) was released on Jan 27, 2026.

### Additions in 3.1.0

- `vault_info`: New RPC method to retrieve information about a specific vault (part of XLS-66 Lending Protocol). ([#6156](https://github.com/XRPLF/rippled/pull/6156))

## XRP Ledger server version 3.0.0

[Version 3.0.0](https://github.com/XRPLF/rippled/releases/tag/3.0.0) was released on Dec 9, 2025.

### Additions in 3.0.0

- `ledger_entry`: Supports all ledger entry types with dedicated parsers. ([#5237](https://github.com/XRPLF/rippled/pull/5237))
- `ledger_entry`: New error codes `entryNotFound` and `unexpectedLedgerType` for more specific error handling. ([#5237](https://github.com/XRPLF/rippled/pull/5237))
- `ledger_entry`: Improved error messages with more context (e.g., specifying which field is invalid or missing). ([#5237](https://github.com/XRPLF/rippled/pull/5237))
- `ledger_entry`: Assorted bug fixes in RPC processing. ([#5237](https://github.com/XRPLF/rippled/pull/5237))
- `simulate`: Supports additional metadata in the response. ([#5754](https://github.com/XRPLF/rippled/pull/5754))

## XRP Ledger server version 2.6.2

[Version 2.6.2](https://github.com/XRPLF/rippled/releases/tag/2.6.2) was released on Nov 19, 2025.

This release contains bug fixes only and no API changes.

## XRP Ledger server version 2.6.1

[Version 2.6.1](https://github.com/XRPLF/rippled/releases/tag/2.6.1) was released on Sep 30, 2025.

This release contains bug fixes only and no API changes.

## XRP Ledger server version 2.6.0

[Version 2.6.0](https://github.com/XRPLF/rippled/releases/tag/2.6.0) was released on Aug 27, 2025.

### Additions in 2.6.0

- `account_info`: Added `allowTrustLineLocking` flag in response. ([#5525](https://github.com/XRPLF/rippled/pull/5525))
- `ledger`: Removed the type filter from the RPC command. ([#4934](https://github.com/XRPLF/rippled/pull/4934))
- `subscribe` (`validations` stream): `network_id` is now included. ([#5579](https://github.com/XRPLF/rippled/pull/5579))
- `subscribe` (`transactions` stream): `nftoken_id`, `nftoken_ids`, and `offer_id` are now included in transaction metadata. ([#5230](https://github.com/XRPLF/rippled/pull/5230))

## XRP Ledger server version 2.5.1

[Version 2.5.1](https://github.com/XRPLF/rippled/releases/tag/2.5.1) was released on Sep 17, 2025.

This release contains bug fixes only and no API changes.

## XRP Ledger server version 2.5.0

[Version 2.5.0](https://github.com/XRPLF/rippled/releases/tag/2.5.0) was released on Jun 24, 2025.

### Additions and bugfixes in 2.5.0

- `tx`: Added `ctid` field to the response and improved error handling. ([#4738](https://github.com/XRPLF/rippled/pull/4738))
- `ledger_entry`: Improved error messages in `permissioned_domain`. ([#5344](https://github.com/XRPLF/rippled/pull/5344))
- `simulate`: Improved multi-sign usage. ([#5479](https://github.com/XRPLF/rippled/pull/5479))
- `channel_authorize`: If `signing_support` is not enabled in the config, the RPC is disabled. ([#5385](https://github.com/XRPLF/rippled/pull/5385))
- `subscribe` (admin): Removed webhook queue limit to prevent dropping notifications; reduced HTTP timeout from 10 minutes to 30 seconds. ([#5163](https://github.com/XRPLF/rippled/pull/5163))
- `ledger_data` (gRPC): Fixed crashing issue with some invalid markers. ([#5137](https://github.com/XRPLF/rippled/pull/5137))
- `account_lines`: Fixed error with `no_ripple` and `no_ripple_peer` sometimes showing up incorrectly. ([#5345](https://github.com/XRPLF/rippled/pull/5345))
- `account_tx`: Fixed issue with incorrect CTIDs. ([#5408](https://github.com/XRPLF/rippled/pull/5408))

## XRP Ledger server version 2.4.0

[Version 2.4.0](https://github.com/XRPLF/rippled/releases/tag/2.4.0) was released on March 4, 2025.

### Additions and bugfixes in 2.4.0

- `simulate`: A new RPC that executes a [dry run of a transaction submission](https://github.com/XRPLF/XRPL-Standards/tree/master/XLS-0069d-simulate#2-rpc-simulate). ([#5069](https://github.com/XRPLF/rippled/pull/5069))
- Signing methods (`sign`, `sign_for`, `submit`): Autofill fees better, properly handle transactions without a base fee, and autofill the `NetworkID` field. ([#5069](https://github.com/XRPLF/rippled/pull/5069))
- `ledger_entry`: `state` is added as an alias for `ripple_state`. ([#5199](https://github.com/XRPLF/rippled/pull/5199))
- `ledger`, `ledger_data`, `account_objects`: Support filtering ledger entry types by their canonical names (case-insensitive). ([#5271](https://github.com/XRPLF/rippled/pull/5271))
- `validators`: Added new field `validator_list_threshold` in response. ([#5112](https://github.com/XRPLF/rippled/pull/5112))
- `server_info`: Added git commit hash info on admin connection. ([#5225](https://github.com/XRPLF/rippled/pull/5225))
- `server_definitions`: Changed larger `UInt` serialized types to `Hash`. ([#5231](https://github.com/XRPLF/rippled/pull/5231))

## XRP Ledger server version 2.3.1

[Version 2.3.1](https://github.com/XRPLF/rippled/releases/tag/2.3.1) was released on Jan 29, 2025.

This release contains bug fixes only and no API changes.

## XRP Ledger server version 2.3.0

[Version 2.3.0](https://github.com/XRPLF/rippled/releases/tag/2.3.0) was released on Nov 25, 2024.

### Breaking changes in 2.3.0

- `book_changes`: If the requested ledger version is not available on this node, a `ledgerNotFound` error is returned and the node does not attempt to acquire the ledger from the p2p network (as with other non-admin RPCs). Admins can still attempt to retrieve old ledgers with the `ledger_request` RPC.

### Additions and bugfixes in 2.3.0

- `book_changes`: Returns a `validated` field in its response. ([#5096](https://github.com/XRPLF/rippled/pull/5096))
- `book_changes`: Accepts shortcut strings (`current`, `closed`, `validated`) for the `ledger_index` parameter. ([#5096](https://github.com/XRPLF/rippled/pull/5096))
- `server_definitions`: Include `index` in response. ([#5190](https://github.com/XRPLF/rippled/pull/5190))
- `account_nfts`: Fix issue where unassociated marker would return incorrect results. ([#5045](https://github.com/XRPLF/rippled/pull/5045))
- `account_objects`: Fix issue where invalid marker would not return an error. ([#5046](https://github.com/XRPLF/rippled/pull/5046))
- `account_objects`: Disallow filtering by ledger entry types that an account cannot hold. ([#5056](https://github.com/XRPLF/rippled/pull/5056))
- `tx`: Allow lowercase CTID. ([#5049](https://github.com/XRPLF/rippled/pull/5049))
- `feature`: Better error handling for invalid values of `feature`. ([#5063](https://github.com/XRPLF/rippled/pull/5063))

## XRP Ledger server version 2.2.0

[Version 2.2.0](https://github.com/XRPLF/rippled/releases/tag/2.2.0) was released on Jun 5, 2024. The following additions are non-breaking (because they are purely additive):

- `feature`: Add a non-admin mode for users. (It was previously only available to admin connections.) The method returns an updated list of amendments, including their names and other information. ([#4781](https://github.com/XRPLF/rippled/pull/4781))

## XRP Ledger server version 2.0.1

[Version 2.0.1](https://github.com/XRPLF/rippled/releases/tag/2.0.1) was released on Jan 29, 2024. The following additions are non-breaking:

- `path_find`: Fixes unbounded memory growth. ([#4822](https://github.com/XRPLF/rippled/pull/4822))

## XRP Ledger server version 2.0.0

[Version 2.0.0](https://github.com/XRPLF/rippled/releases/tag/2.0.0) was released on Jan 9, 2024. The following additions are non-breaking (because they are purely additive):

- `server_definitions`: A new RPC that generates a `definitions.json`-like output that can be used in XRPL libraries.
- In `Payment` transactions, `DeliverMax` has been added. This is a replacement for the `Amount` field, which should not be used. Typically, the `delivered_amount` (in transaction metadata) should be used. To ease the transition, `DeliverMax` is present regardless of API version, since adding a field is non-breaking.
- API version 2 has been moved from beta to supported, meaning that it is generally available (regardless of the `beta_rpc_api` setting). The full list of changes is in [API-VERSION-2.md](API-VERSION-2.md).

## XRP Ledger server version 1.12.0

[Version 1.12.0](https://github.com/XRPLF/rippled/releases/tag/1.12.0) was released on Sep 6, 2023. The following additions are non-breaking (because they are purely additive):

- `server_info`: Added `ports`, an array which advertises the RPC and WebSocket ports. This information is also included in the `/crawl` endpoint (which calls `server_info` internally). `grpc` and `peer` ports are also included. ([#4427](https://github.com/XRPLF/rippled/pull/4427))
  - `ports` contains objects, each containing a `port` for the listening port (a number string), and a `protocol` array listing the supported protocols on that port.
  - This allows crawlers to build a more detailed topology without needing to port-scan nodes.
  - (For peers and other non-admin clients, the info about admin ports is excluded.)
- Clawback: The following additions are gated by the Clawback amendment (`featureClawback`). ([#4553](https://github.com/XRPLF/rippled/pull/4553))
  - Adds an [AccountRoot flag](https://xrpl.org/accountroot.html#accountroot-flags) called `lsfAllowTrustLineClawback`. ([#4617](https://github.com/XRPLF/rippled/pull/4617))
    - Adds the corresponding `asfAllowTrustLineClawback` [AccountSet Flag](https://xrpl.org/accountset.html#accountset-flags) as well.
    - Clawback is disabled by default, so if an issuer desires the ability to claw back funds, they must use an `AccountSet` transaction to set the AllowTrustLineClawback flag. They must do this before creating any trust lines, offers, escrows, payment channels, or checks.
  - Adds the [Clawback transaction type](https://github.com/XRPLF/XRPL-Standards/blob/master/XLS-39d-clawback/README.md#331-clawback-transaction), containing these fields:
    - `Account`: The issuer of the asset being clawed back. Must also be the sender of the transaction.
    - `Amount`: The amount being clawed back, with the `Amount.issuer` being the token holder's address.
- Adds [AMM](https://github.com/XRPLF/XRPL-Standards/discussions/78) ([#4294](https://github.com/XRPLF/rippled/pull/4294), [#4626](https://github.com/XRPLF/rippled/pull/4626)) feature:
  - Adds `amm_info` API to retrieve AMM information for a given tokens pair.
  - Adds `AMMCreate` transaction type to create `AMM` instance.
  - Adds `AMMDeposit` transaction type to deposit funds into `AMM` instance.
  - Adds `AMMWithdraw` transaction type to withdraw funds from `AMM` instance.
  - Adds `AMMVote` transaction type to vote for the trading fee of `AMM` instance.
  - Adds `AMMBid` transaction type to bid for the Auction Slot of `AMM` instance.
  - Adds `AMMDelete` transaction type to delete `AMM` instance.
  - Adds `sfAMMID` to `AccountRoot` to indicate that the account is `AMM`'s account. `AMMID` is used to fetch `ltAMM`.
  - Adds `lsfAMMNode` `TrustLine` flag to indicate that one side of the `TrustLine` is `AMM` account.
  - Adds `tfLPToken`, `tfSingleAsset`, `tfTwoAsset`, `tfOneAssetLPToken`, `tfLimitLPToken`, `tfTwoAssetIfEmpty`,
    `tfWithdrawAll`, `tfOneAssetWithdrawAll` which allow a trader to specify different fields combination
    for `AMMDeposit` and `AMMWithdraw` transactions.
  - Adds new transaction result codes:
    - tecUNFUNDED_AMM: insufficient balance to fund AMM. The account does not have funds for liquidity provision.
    - tecAMM_BALANCE: AMM has invalid balance. Calculated balances greater than the current pool balances.
    - tecAMM_FAILED: AMM transaction failed. Fails due to a processing failure.
    - tecAMM_INVALID_TOKENS: AMM invalid LP tokens. Invalid input values, format, or calculated values.
    - tecAMM_EMPTY: AMM is in empty state. Transaction requires AMM in non-empty state (LP tokens > 0).
    - tecAMM_NOT_EMPTY: AMM is not in empty state. Transaction requires AMM in empty state (LP tokens == 0).
    - tecAMM_ACCOUNT: AMM account. Clawback of AMM account.
    - tecINCOMPLETE: Some work was completed, but more submissions required to finish. AMMDelete partially deletes the trustlines.

## XRP Ledger server version 1.11.0

[Version 1.11.0](https://github.com/XRPLF/rippled/releases/tag/1.11.0) was released on Jun 20, 2023.

### Breaking changes in 1.11

- Added the ability to mark amendments as obsolete. For the `feature` admin API, there is a new possible value for the `vetoed` field. ([#4291](https://github.com/XRPLF/rippled/pull/4291))
  - The value of `vetoed` can now be `true`, `false`, or `"Obsolete"`.
- Removed the acceptance of seeds or public keys in place of account addresses. ([#4404](https://github.com/XRPLF/rippled/pull/4404))
  - This simplifies the API and encourages better security practices (i.e. seeds should never be sent over the network).
- For the `ledger_data` method, when all entries are filtered out, the `state` field of the response is now an empty list (in other words, an empty array, `[]`). (Previously, it would return `null`.) While this is technically a breaking change, the new behavior is consistent with the documentation, so this is considered only a bug fix. ([#4398](https://github.com/XRPLF/rippled/pull/4398))
- If and when the `fixNFTokenRemint` amendment activates, there will be a new AccountRoot field, `FirstNFTSequence`. This field is set to the current account sequence when the account issues their first NFT. If an account has not issued any NFTs, then the field is not set. ([#4406](https://github.com/XRPLF/rippled/pull/4406))
  - There is a new account deletion restriction: an account can only be deleted if `FirstNFTSequence` + `MintedNFTokens` + `256` is less than the current ledger sequence.
  - This is potentially a breaking change if clients have logic for determining whether an account can be deleted.
- NetworkID
  - For sidechains and networks with a network ID greater than 1024, there is a new [transaction common field](https://xrpl.org/transaction-common-fields.html), `NetworkID`. ([#4370](https://github.com/XRPLF/rippled/pull/4370))
    - This field helps to prevent replay attacks and is now required for chains whose network ID is 1025 or higher.
    - The field must be omitted for Mainnet, so there is no change for Mainnet users.
  - There are three new local error codes:
    - `telNETWORK_ID_MAKES_TX_NON_CANONICAL`: a `NetworkID` is present but the chain's network ID is less than 1025. Remove the field from the transaction, and try again.
    - `telREQUIRES_NETWORK_ID`: a `NetworkID` is required, but is not present. Add the field to the transaction, and try again.
    - `telWRONG_NETWORK`: a `NetworkID` is specified, but it is for a different network. Submit the transaction to a different server which is connected to the correct network.

### Additions and bug fixes in 1.11

- Added `nftoken_id`, `nftoken_ids` and `offer_id` meta fields into NFT `tx` and `account_tx` responses. ([#4447](https://github.com/XRPLF/rippled/pull/4447))
- Added an `account_flags` object to the `account_info` method response. ([#4459](https://github.com/XRPLF/rippled/pull/4459))
- Added `NFTokenPages` to the `account_objects` RPC. ([#4352](https://github.com/XRPLF/rippled/pull/4352))
- Fixed: `marker` returned from the `account_lines` command would not work on subsequent commands. ([#4361](https://github.com/XRPLF/rippled/pull/4361))

## XRP Ledger server version 1.10.0

[Version 1.10.0](https://github.com/XRPLF/rippled/releases/tag/1.10.0)
was released on Mar 14, 2023.

### Breaking changes in 1.10

- If the `XRPFees` feature is enabled, the `fee_ref` field will be
  removed from the [ledger subscription stream](https://xrpl.org/subscribe.html#ledger-stream), because it will no longer
  have any meaning.

# Unit tests for API changes

The following information is useful to developers contributing to this project:

The purpose of unit tests is to catch bugs and prevent regressions. In general, it often makes sense to create a test function when there is a breaking change to the API. For APIs that have changed in a new API version, the tests should be modified so that both the prior version and the new version are properly tested.

To take one example: for `account_info` version 1, WebSocket and JSON-RPC behavior should be tested. The latest API version, i.e. API version 2, should be tested over WebSocket, JSON-RPC, and command line.
