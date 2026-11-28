# API Changelog

This changelog is intended to list all updates to the [public API methods](https://xrpl.org/public-api-methods.html).

For info about how [API versioning](https://xrpl.org/request-formatting.html#api-versioning) works, including examples, please view the [XLS-22d spec](https://github.com/XRPLF/XRPL-Standards/discussions/54). For details about the implementation of API versioning, view the [implementation PR](https://github.com/XRPLF/rippled/pull/3155). API versioning ensures existing integrations and users continue to receive existing behavior, while those that request a higher API version will experience new behavior.

The API version controls the API behavior you see. This includes what properties you see in responses, what parameters you're permitted to send in requests, and so on. You specify the API version in each of your requests. When a breaking change is introduced to the `xrpld` API, a new version is released. To avoid breaking your code, you should set (or increase) your version when you're ready to upgrade.

The [commandline](https://xrpl.org/docs/references/http-websocket-apis/api-conventions/request-formatting/#commandline-format) sends `api_version` 1 unless the request names one. The `json` command sends the `api_version` of its JSON argument, and the `json2` command sends the `api_version` that its request names at its top level or in `params`. The client refuses a `json2` request that names two different versions in these two places, with `invalidParams`. The client sends a version of 3 or above at the top level of the request, beside `method`, and a lower version in `params`. The client sends a `json2` batch in which each request names a version of 3 or above as a JSON array, with the version at the top level of each entry. The command line is intended for ad-hoc usage by humans, not programs or automated scripts. The command line is not meant for use in production code.

For a log of breaking changes, see the **API Version [number]** headings. In general, breaking changes are associated with a particular API Version number. For non-breaking changes, scroll to the **XRP Ledger version [x.y.z]** headings. Non-breaking changes are associated with a particular XRP Ledger (`xrpld`) release.

## API Version 3 (Beta)

API version 3 is currently a beta API. To use it, set `[beta_rpc_api]` to `1` in the xrpld configuration. The section must hold one value line: a header with no line below it leaves the flag off. See [API-VERSION-3.md](API-VERSION-3.md) for the full list of changes in API version 3.

## API Version 2

API version 2 is available in `xrpld` version 2.0.0 and later. See [API-VERSION-2.md](API-VERSION-2.md) for the full list of changes in API version 2.

## API Version 1

This version is supported by all `xrpld` versions. For WebSocket and HTTP JSON-RPC requests, it is currently the default API version used when no `api_version` is specified.

## XRP Ledger server version 3.6.0

Version 3.6.0 is not yet released.

### Breaking changes in 3.6.0

- A WebSocket frame that does not parse, exceeds the request size limit or is not a JSON object is answered `{"type": "error", "error": "jsonInvalid", "size": <bytes>}`, at every API version. The reply has the size of the frame in `size`, where it had the text of the frame in `value`. The server does not send back the text of a frame that it did not accept. Such a frame can be larger than the request size limit, and a secret in text that does not parse cannot be masked. ([#8778](https://github.com/XRPLF/rippled/pull/8778))
- A JSON string that holds a NUL character, written as `\u0000` or as a raw byte, does not parse. The message of the parser is `Null character in string`. This applies to every reader of JSON, at every API version. A request on the HTTP or the WebSocket transport gets the reply to a body that does not parse. The same rule applies to the `[rpc_startup]` and `[validator_token]` configuration sections, a validator list, the reply of a validator list site, the body of a peer redirect and a ledger file that the server loads at startup, and to the JSON arguments and the server reply that the command line client reads. ([#8782](https://github.com/XRPLF/rippled/pull/8782))
- The `ripplerpc` request field, which selects the shape of the JSON-RPC reply envelope, must be `"1.0"`, `"2.0"` or `"3.0"`. A lone request with a different string gets HTTP 400 and the plain text `ripplerpc is not a supported version`, and is charged as a malformed request. An entry of a `"method": "batch"` request with such a value gets that text with code -32602 in its own reply, and the batch gets HTTP 200. This applies to the JSON-RPC (HTTP) transport at every API version. A WebSocket request is not checked. A client that sends a different value, for example `"2"`, `"2.00"` or `"abc"`, must send one of the three values or omit the field. ([#8494](https://github.com/XRPLF/rippled/pull/8494))
- A request body that the JSON-RPC (HTTP) transport rejects before it reads a request gets one of three plain texts at HTTP 400, at every API version. A body above the size limit gets `Request is too large`. A body that is `{}` or `null` gets `Request is empty`. Each other body that does not parse gets `Unable to parse request: ` and the message of the parser. The two new texts replace `Unable to parse request: ` with no message. ([#8495](https://github.com/XRPLF/rippled/pull/8495))
- `batch`: A `"method": "batch"` request with an empty `params` array gets HTTP 400 and the plain text `Request is empty`, at every API version, and is charged as a malformed request. ([#8498](https://github.com/XRPLF/rippled/pull/8498))
- `batch`: A `"method": "batch"` request with more than 100 entries gets HTTP 400 and the plain text `Batch has too many entries`, at every API version, and is charged as a malformed request. No entry is dispatched. ([#8498](https://github.com/XRPLF/rippled/pull/8498))
- `subscribe`: All subscriptions of one connection are served at one `api_version`, which the first `subscribe` call fixes (version 1 when it names none), also when the server refuses that call. A later `subscribe` call that names another version gets `apiVersionConflict` (code 123, HTTP 400) and registers nothing. For a subscriber that a `url` names, the version belongs to the `url`. ([#8501](https://github.com/XRPLF/rippled/pull/8501))
- A JSON-RPC (HTTP) request with a top-level `api_version` that is an integer of 3 or above gets HTTP 400 and the plain text `invalid_API_version` when the server does not serve that version (3 without `[beta_rpc_api]`, or a higher number), and is charged as a malformed request. A request with such a top-level value that the server serves gets HTTP 400 and the plain text `Request names api_version in params` when its `params` has an `api_version` member. The server does not read a top-level value that is below 3 or is not an integer. ([#8502](https://github.com/XRPLF/rippled/pull/8502))
- `batch`: A `"method": "batch"` request is served at API versions 1 and 2 only. An entry that names API version 3 or above gets `invalid_API_version` in its own reply. A request that names an `api_version` of 3 or above at its top level is one request, and API version 3 has no `batch` method: such a request with `"method": "batch"` gets the reply of an unknown method. ([#8502](https://github.com/XRPLF/rippled/pull/8502))
- A JSON-RPC (HTTP) request body that is a JSON array, and that the server cannot serve as a batch, gets a JSON-RPC error object at HTTP 400 with a null `id`, at every API version, and is charged as a malformed request. The code is -32600 with the reason in `data`: `Request is empty` (an empty array), `Batch has too many entries` (more than 100 entries), `Batch requires API version 3 or above` (no entry names, at its top level, a version of 3 or above that the server serves), `Batch entries name different versions` and `Batch entry names api_version in params` (an entry has an `api_version` member in its `params`). An array that names an API version only in entries whose version the server does not serve gets code -32606 with the message `invalid_API_version`: this is the reply to an array at API version 3 on a server with no `[beta_rpc_api]`. An array in which no entry is a JSON object gets HTTP 400 and an array of error objects, one for each entry, with `Request is not a JSON object`, and each entry is charged. ([#8505](https://github.com/XRPLF/rippled/pull/8505))

### Additions in 3.6.0

- API version 3 (beta, needs `[beta_rpc_api]`): `transaction_entry` answers `invalidParams` with the message `Command 'transaction_entry' needs a closed ledger.` for a request on the open ledger. API versions 1 and 2 answer `notYetImplemented`. ([#8491](https://github.com/XRPLF/rippled/pull/8491))
- A JSON-RPC (HTTP) request can send `params` as an object, `"params": {"account": "r..."}`, in addition to an array of one object. This applies to every API version. The server reads the admin credentials, and an `api_version` below 3, from that object. An entry of a `"method": "batch"` request has its arguments at the top level of the entry. ([#8497](https://github.com/XRPLF/rippled/pull/8497))
- API version 3 (beta, needs `[beta_rpc_api]`): `ledger_entry` reports `malformedRequest` and each `malformed*` token with the `error_code` of the token (107, and 109 to 122). API versions 1 and 2 report 31 with each of these tokens. ([#8500](https://github.com/XRPLF/rippled/pull/8500))
- A JSON-RPC (HTTP) request names an `api_version` of 3 or above at its top level, beside `method` and `id`, and not in `params`. A request whose `params` names a version of 3 or above that the server serves gets HTTP 400 and the plain text `Request names api_version in params`. A request names version 1 or 2 in `params`. The command line client sends a version of 3 or above at the top level of its request. ([#8502](https://github.com/XRPLF/rippled/pull/8502))
- API version 3 (beta, needs `[beta_rpc_api]`): the reply to a JSON-RPC (HTTP) request is a JSON-RPC 2.0 response object. ([#8503](https://github.com/XRPLF/rippled/pull/8503))
  - Each reply has `"jsonrpc": "2.0"` and `id`. The `id` is the top-level `id` of the request, or `null` when the request has none. The server does not read `ripplerpc`.
  - A success has the result of the handler in `result`, with no `status` member. A failure has `error` with `code` and `message`, and no `result`.
  - An error that a handler reports has the code -32000 and the text of the handler in `message`. `data.error` and `data.error_code` have the XRPL token and code, and `data` has each other member that the handler reported. When the handler reports `error_exception`, that text is the `message`, and `data.error_message` has the message of the command. A method that the server does not have has the code -32601, the message `Method not found`, the token `unknownCmd` in `data.error` and the text of the handler in `data.error_message`.
  - A request that the server rejects before a handler runs gets an error object with no copy of the request. The code is -32600 `Invalid Request` for an `id` that is not a string, a number or `null` (the reply has a null `id`), for a request that names no method (`Missing method`), for a method that is not a string (`method is not a string`), for two different methods (`command and method disagree`) and for an empty method (`method is empty`). The code is -32602 `Invalid params` for a `params` that is not an object, an empty array, or an array of one object or `null`. For these two codes, `data` has the reason as a string. The code is -32604 for a sender that the server is too loaded to serve and -32605 for a forbidden request, with the reason in `message`. The server checks the `id` first, then the method, then the role. Before these checks, a lone request that names API version 3 at its top level and has an `api_version` member in `params` gets -32600 with `Request names api_version in params` in `data`.
  - A lone request gets the HTTP status of its outcome. A rejection gets 400, or 403 for a forbidden request, or 503 for a sender that the server is too loaded to serve. An error that a handler reports gets the status that the error table names for the XRPL code, with two exceptions: `unknownCmd` gets 404 and `noPermission` gets 403. So `actMalformed`, `alreadyMultisig` and `alreadySingleSig` get 400 and `actNotFound` gets 404. At API versions 1 and 2 these four codes get 200, also with `ripplerpc: "3.0"`.
  - The `warning`, `warnings` and `deprecated` notices of a command are at the top level of the reply. The load notice is one more entry of the top-level `warnings` array, `{"id": 2003, "message": "You are about to be rate limited"}`. There is no `warning: "load"` member.
  - A `params` that is `null` or an empty string gets -32602. API versions 1 and 2 read it as an empty parameter object.
  - A lone request that names an `api_version` that the server does not serve gets the plain text `invalid_API_version`.
  - API versions 1 and 2 do not change.
- API version 3 (beta, needs `[beta_rpc_api]`): the reply to a WebSocket request is the JSON-RPC 2.0 response object that a JSON-RPC (HTTP) request gets, with one more member, `"type": "response"`. ([#8504](https://github.com/XRPLF/rippled/pull/8504))
  - The `id` is the `id` of the message, or `null` when the message has none.
  - A `command` or a `method` that is `null` is an absent member, on the two transports. API versions 1 and 2 refuse such a WebSocket message with `missingCommand`.
  - A message that the server rejects before a handler runs gets the code and the reason that the JSON-RPC transport gives for the same condition, and the server checks in the same order: the `id`, then the method, then the role. The code is -32600 `Invalid Request` for an `id` that is not a string, a number or `null`, for a message with no `command` and no `method` (`Missing method`), for a `command` or a `method` that is not a string (`method is not a string`), for two different names (`command and method disagree`) and for an empty name (`method is empty`). The code is -32605 `Forbidden` for a role that the server refuses.
  - The load notice is one more entry of the top-level `warnings` array, as on the JSON-RPC transport, so a `warning` of a command stays in the reply.
  - A message that names an `api_version` that the server does not serve gets the `invalid_API_version` reply of API versions 1 and 2.
  - API versions 1 and 2 do not change on this transport.
- API version 3 (beta, needs `[beta_rpc_api]`): a JSON-RPC (HTTP) request body that is a JSON array is served as a JSON-RPC 2.0 batch. ([#8505](https://github.com/XRPLF/rippled/pull/8505))
  - Each entry is a request with its own `id`, and with its arguments in `params` as in a lone request. The reply is a JSON array at HTTP 200 with one response object for each entry, in the order of the request. An entry with no `id` gets a response object with a null `id`.
  - One batch is served at one API version. One entry or more must name `api_version` 3 or above at its top level. An entry with an `api_version` member in its `params` refuses the batch. An entry that names no version is served at that version. An entry that names a version that the server does not serve gets -32606 in its position. An entry that is not a JSON object gets -32600 with `Request is not a JSON object`.
  - An array has a maximum of 100 entries, counted before an entry is read.
  - Each entry of an array from a sender that the server is too loaded to serve gets -32604 with `Server is overloaded`. An entry that is not a JSON object, or that names a version that the server does not serve, gets its own error.
  - The array is the only batch form of API version 3. The command line client sends a `json2` batch as an array when each request in it names an `api_version` of 3 or above, and as a `"method": "batch"` request otherwise.
- API version 3 (beta, needs `[beta_rpc_api]`): a message that a subscription sends on a WebSocket connection is a JSON-RPC 2.0 notification. ([#8506](https://github.com/XRPLF/rippled/pull/8506))
  - The notification has `"jsonrpc": "2.0"`, `method` and `params`, and no `id`. `method` has the value that `type` has at API versions 1 and 2, and `params` has the other members of the message.
  - A `path_find` update is a notification with the method `path_find`. Its shape follows the API version of its `path_find create` request, not the version of the subscriptions of the connection. The `id` of that request is in `params`. An update that reports an error has the error members in `params`, and no `id`.
  - A subscriber that a `url` names gets the `event` call of API versions 1 and 2.
  - API versions 1 and 2 do not change.
- API version 3 (beta, needs `[beta_rpc_api]`): the server refuses each request field that has a newer name. The reply is `invalidParams` with a message that names the field to use. ([#8785](https://github.com/XRPLF/rippled/pull/8785))
  - `subscribe`, `unsubscribe`: the stream `rt_transactions` (use `transactions_proposed`), `rt_accounts` (use `accounts_proposed`), and `both_sides` in an entry of `books` (use `both`).
  - `subscribe`: `state_now` in an entry of `books` (use `snapshot`).
  - `subscribe` with a `url`: `username` and `password` (use `url_username` and `url_password`), and a login inside the `url`, as in `http://user:password@host/`. A request for a `url` that already has a subscriber changes the login of that subscriber to the `url_username` and `url_password` that it has.
  - Each command that selects its ledger by `ledger`: use `ledger_index` or `ledger_hash`.
  - API versions 1 and 2 do not change.
- The command line client reads its exit status from `error.data.error_code` of a reply at API version 3. ([#8503](https://github.com/XRPLF/rippled/pull/8503))

### Bugfixes in 3.6.0

- `log_level`: The `severity` and `partition` parameters now return `invalidParams` when supplied with non-string values, instead of causing an internal error. ([#7595](https://github.com/XRPLF/rippled/pull/7595))
- The server masks each secret that a client sends, at every depth of the request, in the copy of the request that an error reply returns. The secret fields are `admin_password`, `admin_user`, `master_key`, `master_seed`, `master_seed_hex`, `passphrase`, `password`, `secret`, `seed`, `seed_hex`, `url`, `url_password`, `url_username`, `username`, `validation_key`, `validation_private_key` and `validation_seed`. This applies to every transport and every API version. ([#8778](https://github.com/XRPLF/rippled/pull/8778))
  - A member with one of these names inside an echoed `id`, `jsonrpc`, `ripplerpc` or `api_version` is masked too.
  - A `url` is masked whole, with or without a login in it.
  - `wallet_propose` and `validation_create` return the keys that they generate to the client.
  - For a request that does not parse, the client receives the message of the parser.
- The command line client masks the secret fields in its output. ([#8779](https://github.com/XRPLF/rippled/pull/8779))
  - The output of a command that the server rejected has `request` (from the server) and `request_sent` (from the client), both masked.
  - `rpc` has the arguments as typed, with `<masked>` in place of an argument that is a secret of the request and of each secret field of an argument that is JSON text. When the client refuses the command line, `rpc` has `<masked>` in place of each argument.
  - The client prints the keys that `wallet_propose` and `validation_create` return.
- `simulate`: a `tx_json` that has a member named `error` is handled as each other `tx_json` with an unknown field, at every API version: the reply is `invalidParams` with the message `Field 'tx_json.error' is unknown.`. ([#8499](https://github.com/XRPLF/rippled/pull/8499))
- A reply with the HTTP status 402 or 502 has a status line. A request that sends `ripplerpc: "3.0"` gets 402 with `highFee` from `sign` or `submit`, and 502 with `dbDeserialization` from `tx`. ([#8492](https://github.com/XRPLF/rippled/pull/8492))
- On the JSON-RPC (HTTP) transport, an error reply has an `error_message` member only when the error has a message and the request sends no `ripplerpc` or `ripplerpc: "1.0"`, at every log level. ([#8494](https://github.com/XRPLF/rippled/pull/8494))
- The command line client reports a reply with the HTTP status 400 and a plain-text body as `invalidParams`, with the text of the server in `error_what`. ([#8494](https://github.com/XRPLF/rippled/pull/8494))
- In a JSON-RPC (HTTP) request, a `method` member inside `params` that is not a string names no command: the reply is `unknownCmd`, at API versions 1 and 2. The same applies to a `command` or `method` member of an `[rpc_startup]` command. A WebSocket request with such a member gets `missingCommand`. ([#8783](https://github.com/XRPLF/rippled/pull/8783))
- `batch`: Each entry of a `"method": "batch"` request reports the role and the user name that it reports when sent alone. ([#8496](https://github.com/XRPLF/rippled/pull/8496))
- `batch`: The server reads `admin_user` and `admin_password` of an entry of a `"method": "batch"` request from the entry itself when the entry has no `params` member. This applies to the JSON-RPC (HTTP) transport at every API version. The command line client adds the two values of its configuration to each entry of a `json2` batch. ([#8497](https://github.com/XRPLF/rippled/pull/8497))
- `sign`, `sign_for`, `submit` and `submit_multisigned`: when the server has no current ledger, the error is `noCurrent` at API version 1 and `notSynced` at API version 2, by the version that the request is served at. This applies also to an entry of a `"method": "batch"` request that names its version in `params`. ([#8497](https://github.com/XRPLF/rippled/pull/8497))
- A request that the server rejects for its form before a command runs is charged as a malformed request, on the JSON-RPC (HTTP) and the WebSocket transport, at every API version. A WebSocket connection at or above the drop threshold that sends a frame that the server cannot read is closed and gets no reply. ([#8498](https://github.com/XRPLF/rippled/pull/8498))
- `subscribe`, `path_find`: A `path_find` request does not change the API version of the subscriptions of its connection. ([#8501](https://github.com/XRPLF/rippled/pull/8501))

## XRP Ledger server version 3.5.0

Version 3.5.0 is not yet released.

### Breaking changes in 3.5.0

- The `XChainBridge` amendment and its ledger entries and transactions are removed. `XChainBridge` and `fixXChainRewardRounding` are now obsolete and can no longer be voted for; neither was ever enabled on Mainnet. `ledger_entry` no longer accepts `bridge`, `xchain_owned_claim_id`, or `xchain_owned_create_account_claim_id`; `account_objects` no longer accepts those values in `type`; and `server_definitions` no longer lists the removed ledger entry types, transaction types, fields, and the `XChainBridge` serialized type.
- `subscribe` (`ledger` stream): The deprecated `fee_ref` field has been removed unconditionally from both the `subscribe` response and the `ledgerClosed` stream messages. It was previously only omitted when the `XRPFees` amendment was enabled; that amendment has now been retired, so the field is never returned. This applies to all API versions.

### Additions in 3.5.0

- `subscribe`, `unsubscribe`: Added an optional `mpt_issuances` request field, an array of MPT issuance IDs (hex strings). Subscribers receive the same `transaction` message as the `transactions` stream for each validated transaction whose metadata affects a subscribed issuance. MPT issuance subscriptions count toward the per-connection subscription limit. An empty array, a non-array value, or an invalid ID returns `invalidParams`. ([#5671](https://github.com/XRPLF/rippled/pull/5671))
- `ledger_entry`: Add full support for checks, NFT offers, payment channels, and signer lists. ([#6319](https://github.com/XRPLF/rippled/pull/6319))

### Bugfixes in 3.5.0

- `channel_authorize`: The `channel_id` field now returns an `invalidParams` error if the value is not a string. [#7582](https://github.com/XRPLF/rippled/pull/7582)
- `channel_verify`: The `channel_id` and `signature` fields now return an `invalidParams` error if the value is not a string. [#7582](https://github.com/XRPLF/rippled/pull/7582)
- `account_currencies`, `account_nfts`, `account_offers`: A request with more than one problem may now report a different one of them. An invalid `ledger_hash` or `ledger_index` is reported before an invalid or missing `account`. An invalid `limit` or `marker` is reported before `lgrNotFound` or `actNotFound`, and for `account_offers` also before `actMalformed`. A request with a single problem returns the same error as before. [#8561](https://github.com/XRPLF/rippled/pull/8561)
- `deposit_authorized`: A `credentials` entry that is all zeros (for example `"0"` or 64 `0` characters) now returns a `badCredentials` error instead of looking up a credential that can never exist.
- `account_info`, `account_lines`, `account_channels`: A request with more than one problem may now report a different one of them. An invalid `ledger_hash` or `ledger_index` is reported before a missing or invalid `account`, or `ident` for `account_info`. For `account_lines`, a `peer` that is not a string, or an invalid `limit` or `marker`, is reported before `lgrNotFound`, `actNotFound` or a malformed `account`, and an invalid `limit` or `marker` also before a malformed `peer`. For `account_channels`, a malformed `account` is reported before `lgrNotFound`, and an invalid `destination_account`, `limit` or `marker` before `lgrNotFound` or `actNotFound`. A request with a single problem returns the same error as before. [#8573](https://github.com/XRPLF/rippled/pull/8573)
- `deposit_authorized`, `nft_buy_offers`, `nft_sell_offers`: A request with more than one problem may now report a different one of them. An invalid `ledger_hash` or `ledger_index` is reported before a missing or invalid `source_account`, `destination_account` or `nft_id`, and for `nft_buy_offers` / `nft_sell_offers` also before an invalid `limit`. For `deposit_authorized`, an invalid `credentials` array is reported before `lgrNotFound`, `srcActNotFound`, `dstActNotFound` or `badCredentials`. For `nft_buy_offers` and `nft_sell_offers`, an invalid `marker` is reported before `lgrNotFound` or `objectNotFound`. A request with a single problem returns the same error as before. [#8613](https://github.com/XRPLF/rippled/pull/8613)
- `nft_buy_offers`, `nft_sell_offers`: An `nft_id` that is an array or an object now returns an `invalidParams` error instead of an `internal` error. [#8613](https://github.com/XRPLF/rippled/pull/8613)

### Bugfixes in 3.5.0

- `feature`: The admin-only `vetoed` field now returns `invalidParams` unless its value is a boolean. [#7583](https://github.com/XRPLF/rippled/pull/7583)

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
