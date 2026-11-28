# API Version 3

API version 3 is currently a **beta API**. To use it, set `[beta_rpc_api]` to `1` in the xrpld configuration. The section must hold one value line: a header with no line below it leaves the flag off. Clients specify `"api_version" : 3` in each request.

For info about how [API versioning](https://xrpl.org/request-formatting.html#api-versioning) works, including examples, please view the [XLS-22d spec](https://github.com/XRPLF/XRPL-Standards/discussions/54). For details about the implementation of API versioning, view the [implementation PR](https://github.com/XRPLF/rippled/pull/3155). API versioning ensures existing integrations and users continue to receive existing behavior, while those that request a higher API version will experience new behavior.

## Breaking Changes

### Replies take the JSON-RPC 2.0 envelope

A reply to a version 3 request takes the envelope that the [JSON-RPC 2.0 specification](https://www.jsonrpc.org/specification) defines, on the JSON-RPC (HTTP) transport and on the WebSocket transport. This envelope replaces the three shapes that the `ripplerpc` request field selects at versions 1 and 2. The section [Deviations from the specification](#deviations-from-the-specification) lists each place where the server does not follow the specification.

A successful reply has the payload in `result`:

```json
{
  "jsonrpc": "2.0",
  "id": 7,
  "result": { "ledger_hash": "F742...", "ledger_index": 2 }
}
```

A failure has it in `error`:

```json
{
  "jsonrpc": "2.0",
  "id": 7,
  "error": {
    "code": -32000,
    "message": "Account malformed.",
    "data": { "error": "actMalformed", "error_code": 35 }
  }
}
```

Compared with versions 1 and 2:

- **`jsonrpc` is always present.** Its value is `"2.0"`.
- **`id` is the top-level `id` of the request.** A request with no `id` gets `"id": null`. At versions 1 and 2, a lone request on the JSON-RPC transport gets an `id` in its reply only when the `id` is inside `params`.
- **`status` is not in the reply.** The presence of `result` or `error` tells whether the call succeeded. The result of the `status` subcommand of `path_find` has no `status` member either. At versions 1 and 2 it has one.
- **A failure that a command reports has `error.code` `-32000`.** `error.message` is the text of the command. `error.data` has the XRPL token (`error`), the XRPL code (`error_code`), and each other member that the command reported about the failure.
- **A method that the server does not have gets `-32601`.** `error.message` is `Method not found`. `error.data` has the token `unknownCmd`, its code 32 and the text `Unknown method.` as `error_message`.
- **`error_exception` is not in the reply.** `submit` and `simulate` report the specific text of a failure in that member at versions 1 and 2. At version 3 that text is `error.message`, and `error.data` keeps the `error_message` of the command.
- **A notice is at the top level of the reply.** The notices are `warning`, `warnings` and `deprecated`. A notice that a command puts at the top level of its result moves to the top level of the reply, beside `jsonrpc`, on a success and on a failure.
- **The load notice is an entry of `warnings`.** A client that is near its resource limit gets one more entry in the top-level `warnings` array: `{"id": 2003, "message": "You are about to be rate limited"}`. At versions 1 and 2 the notice is `"warning": "load"`. At version 3 a `warning` is always the text of a command.
- **The request is not in the reply.**
- **`ripplerpc` is not read.**
- **A `ripple_path_find` result has an `id` only when the `id` is a parameter of the command.** That is the case for a WebSocket request, and for a `params` that has an `id` member. A request with its `id` at the top level and its arguments in `params` gets the `id` in the envelope only.

#### Requests that the server rejects before a command runs

A version 3 request that the server rejects before it reaches a command gets an error object too. The reply has no copy of the request. For the codes `-32600` and `-32602`, `error.message` is the text that the specification fixes, and `error.data` is a string with the reason:

```json
{
  "jsonrpc": "2.0",
  "id": 2,
  "error": {
    "code": -32602,
    "message": "Invalid params",
    "data": "params unparsable"
  }
}
```

For the codes `-32604`, `-32605` and `-32606`, `error.message` is the reason and there is no `error.data`.

The server makes the checks in the order of this table, on each transport. The first check that fails gives the reply.

| Order | Rejection                                                           | HTTP status | `error.code` | `error.message`        | `error.data`                           |
| ----- | ------------------------------------------------------------------- | ----------- | ------------ | ---------------------- | -------------------------------------- |
| 1     | A batch entry names an `api_version` that the server does not serve | none        | `-32606`     | `invalid_API_version`  | none                                   |
| 2     | The connection is over the resource drop threshold (JSON-RPC)       | 503         | `-32604`     | `Server is overloaded` | none                                   |
| 3     | The `id` is an object, an array or a boolean                        | 400         | `-32600`     | `Invalid Request`      | `id is not a string, a number or null` |
| 4     | The request names no method                                         | 400         | `-32600`     | `Invalid Request`      | `Missing method`                       |
| 5     | A method name is not a string                                       | 400         | `-32600`     | `Invalid Request`      | `method is not a string`               |
| 6     | The request has two method names that differ                        | 400         | `-32600`     | `Invalid Request`      | `command and method disagree`          |
| 7     | The method name is an empty string                                  | 400         | `-32600`     | `Invalid Request`      | `method is empty`                      |
| 8     | The role of the caller does not permit the command                  | 403         | `-32605`     | `Forbidden`            | none                                   |
| 9     | `params` has a form that the server does not accept (JSON-RPC)      | 400         | `-32602`     | `Invalid params`       | `params unparsable`                    |

Notes on the table:

- Before check 1, a lone JSON-RPC request that names version 3 at its top level and has an `api_version` member in `params` gets `-32600`, `Invalid Request` and `Request names api_version in params` in `error.data`, at HTTP 400. See [Requests can have the form of the specification](#requests-can-have-the-form-of-the-specification).
- A WebSocket reply has no HTTP status. A batch entry has no HTTP status of its own, see [Batch requests](#batch-requests).
- The reply to an `id` that the server refuses has `"id": null`.
- The method names of a JSON-RPC request are the top-level `method` and a `method` member in `params`. A request with no top-level `method` names no method.
- The method names of a WebSocket request are `command` and `method`. A request with neither member names no method.
- A method name that is null is an absent member, on each transport. So a request whose names are all null or absent gets `Missing method`, and a null name beside a string name does not count as a second name.
- The accepted forms of `params` are listed in [Requests can have the form of the specification](#requests-can-have-the-form-of-the-specification).
- A WebSocket sender that is over the drop threshold is disconnected with no reply, at every version.
- A command that only an admin can call, called with no admin role, gets `-32605`. A refusal that a command makes itself has an XRPL token and thus the code `-32000`. An example is `noPermission` (HTTP 403) for a `subscribe` that names a `url` with no admin role.

Versions 1 and 2 answer in their own forms: the JSON-RPC transport answers a rejected lone request with the reason as plain text, and the WebSocket transport answers with a token such as `missingCommand` or `forbidden`. On the WebSocket transport those versions also check the method before the role: a caller with no admin role that sends `{"command": "peers", "method": "ping"}` gets `missingCommand`, not `forbidden`. On the JSON-RPC transport, a caller with no admin role that sends `{"method": "peers", "params": [{"method": "ping"}]}` at those versions gets the plain text `Forbidden`.

#### Replies that are not in the envelope

The server gives the version 3 envelope to a lone request only when the request names a version of 3 or above that the server serves. A version 3 client on the JSON-RPC transport must accept a plain-text body for these requests:

| Request                                                                                                                               | HTTP status | Body                                  |
| ------------------------------------------------------------------------------------------------------------------------------------- | ----------- | ------------------------------------- |
| A body larger than 1,000,000 bytes                                                                                                    | 400         | `Request is too large`                |
| A body that does not parse as JSON                                                                                                    | 400         | `Unable to parse request: ...`        |
| `{}` or `null`                                                                                                                        | 400         | `Request is empty`                    |
| A lone request that names an `api_version` that the server does not serve                                                             | 400         | `invalid_API_version`                 |
| A lone request that names API version 3 in `params`, and no version of 3 or above at its top level, on a server that serves version 3 | 400         | `Request names api_version in params` |
| A request to a port that does not have the `http` or `https` protocol                                                                 | 403         | `Forbidden`                           |
| A request to a port with a `user` and a `password`, with no matching Basic authorization                                              | 403         | `Forbidden`                           |
| A request that arrives while the server stops (such a request can also get a result, or no connection)                                | 503         | `Service Unavailable`                 |

The fourth row is the reply to a version 3 client from a server where `[beta_rpc_api]` is off. A client can thus get HTTP 403 in three forms: the plain text of this table, the error object with `-32605` of the table above, and the error object of a command that reports `noPermission`. A `"method": "batch"` request, which is served at versions 1 and 2 only, is refused as a whole with plain text, see [Batch requests](#batch-requests).

A client can get HTTP 503 in three forms too: the plain text of this table, the error object with `-32604` of the table above, and the error object of a command that reports an XRPL error whose HTTP status is 503, for example `notSynced`. A client can receive the status line of the 503 of this table with no body.

The WebSocket transport does not answer with plain text:

- A frame that does not parse, that is not a JSON object, or that is larger than 1,000,000 bytes gets `{"type": "error", "error": "jsonInvalid", "size": <bytes>}` at every version. The reply has the size of the frame. If the sender is over the drop threshold, the server closes the connection with no reply.
- A message that names an `api_version` that the server does not serve gets the reply of versions 1 and 2: `{"type": "response", "status": "error", "error": "invalid_API_version", "request": { ... }}`. The copy of the request has each secret field masked.

#### HTTP status

The HTTP status of the reply to a lone request comes from the rejection (see the table above) or from the XRPL error code, which is in `error.data.error_code`.

- A success gets 200.
- A method that the server does not have (`unknownCmd`, `-32601`) gets 404.
- `noPermission` gets 403.
- Each other error gets the status that the error table of the server has for its code. For example, `actMalformed`, `alreadyMultisig` and `alreadySingleSig` get 400, and `actNotFound` gets 404.

At versions 1 and 2 with `ripplerpc: "3.0"`, `unknownCmd` gets 405 and `noPermission` gets 401, and the four account codes above get 200.

#### The WebSocket reply

A WebSocket reply has one more member, `"type": "response"`. A WebSocket connection also gets messages that the server starts, and `type` lets a client tell a reply from such a message. The reply has no `api_version` member, which a WebSocket reply has at versions 1 and 2.

### Requests can have the form of the specification

The JSON-RPC transport accepts two request forms at version 3 that a client of the specification sends:

```json
{
  "jsonrpc": "2.0",
  "id": 7,
  "method": "ledger_closed",
  "api_version": 3,
  "params": { "ledger_index": "validated" }
}
```

- **`api_version` at the top level**, beside `method` and `id`. `api_version` is an XRPL extension that the specification does not define. A request names version 3 at its top level only:
  - A top-level `api_version` that is an integer of 3 or above selects that version. The server serves it, or refuses the request with `invalid_API_version` when it does not serve it (3 with no `[beta_rpc_api]`, or a higher number). A JSON writer can write the number `3.0` as `3`. The server then receives the integer 3.
  - A request that names version 3 at its top level has no `api_version` member in `params`. When `params` (an object, or the first element of an array) has that member, with any value, the request is refused with `-32600`, `Invalid Request` and `Request names api_version in params` in `error.data`.
  - A request that names version 3 in `params`, and no version of 3 or above at its top level, is refused with HTTP 400 and a plain text. On a server that serves version 3 the text is `Request names api_version in params`. On a server with no `[beta_rpc_api]` the text is `invalid_API_version`.
  - The server does not read a top-level value below 3, or one that is not an integer. Such a request names version 1 or 2 in `params`, as at those versions, and is served at version 1 when it names none. A version that the server does not serve gets `invalid_API_version` wherever the request names it.
- **`params` as an object**, the by-name form of the specification. The array form is also accepted, with one element (an object or `null`) or no element. From version 3, a `params` that is `null`, a string, a number or a boolean is refused with `params unparsable`. So is an array with two or more elements, or with one element that is not an object or `null`. A request with no `params`, with `[]` or with `[null]` is served with no parameters. Versions 1 and 2 also serve `"params": null` and `"params": ""`.

A WebSocket request is one flat object at every version. The method is in `command` or `method`, the other members are the parameters, `api_version` is at the top level, and the server does not read a `params` member. The version of a batch entry is described in [Batch requests](#batch-requests).

#### Use one API version per connection

The server reads `api_version` from each request and answers that request at that version. A connection can thus have requests at different versions. A client that names one version for the life of a connection reads one reply shape, so write a client that way.

For subscriptions this is a rule: **all subscriptions of a connection are served at one `api_version`**. The first `subscribe` request on a connection fixes the version of the connection, also when the server then refuses the request, for example for an unknown stream. A later `subscribe` request that names a different version gets `apiVersionConflict` and registers nothing. A request with no `api_version` names version 1. The reason for the rule is that one event can match two or more subscriptions of a connection, and the server sends one message for it. A client that needs a second version opens a second connection. A request that is not a `subscribe` is not affected: a connection that subscribed at version 3 can call `account_info` at version 1. A `path_find` request fixes no version.

A subscriber named by a `url` is identified by the `url` only, so the rule applies to every caller that names that `url`. A refused first `subscribe` for a `url` fixes the version of that `url` too. Four refusals fix nothing, because the server makes them before it looks for the subscriber: a `subscribe` on the JSON-RPC transport with no `url` (`invalidParams`), one that names a `url` with no admin role (`noPermission`), one that names a `url` that the server cannot use (`invalidParams`), and at version 3 one with a request field that version 3 refuses (`invalidParams`, see [Request fields that version 3 refuses](#request-fields-that-version-3-refuses)). To subscribe a `url` at a different version, first send `unsubscribe` with the `url` and each of its streams. This also ends the subscription of each other caller of that `url`. If a `url` can be shared, use a different `url`. An `unsubscribe` removes the subscriber of a `url` only when no stream of it is left. A refused `subscribe` can leave streams, because the server registers the streams of a request in their order and keeps those before the stream that it refuses. `unsubscribe` refuses the stream `book_changes` with `malformedStream`, so a `url` that has this stream keeps its subscriber and its version. Use a different `url` for a different version.

### Batch requests

A top-level JSON array is accepted as a [batch](https://www.jsonrpc.org/specification#batch) on the JSON-RPC transport. The reply is an array at HTTP 200 with one reply for each entry, in the order of the entries. Each reply has the `id` of its entry.

```json
[
  {
    "jsonrpc": "2.0",
    "id": 1,
    "method": "ledger_closed",
    "api_version": 3
  },
  {
    "jsonrpc": "2.0",
    "id": 2,
    "method": "ledger_current",
    "api_version": 3
  }
]
```

An entry of an array is a request of its own. Its arguments and its admin credentials (`admin_user`, `admin_password`) are in `params`, as for a lone request, and it reports the error that it would report alone. Its `api_version` is at its top level. The server does not read an argument at the top level of an entry of an array.

The array is the only batch form of version 3. Version 3 has no `batch` method: a request that names a version of 3 or above at its top level is one request, so with `"method": "batch"` the server reads it as a lone request with a method that it does not have.

The `"method": "batch"` form, which has its entries in `params`, is served at versions 1 and 2 only, with a maximum of 100 entries. Each entry is served at its own version, an entry with no version at version 1, and the top-level `api_version` of the body is not read. An entry that names a version of 3 or above gets `invalid_API_version` in its position, and the other entries are served. An entry is itself the argument object, also when it has a `params` member. The server reads the admin credentials from the entry when the entry has no `params` member, and from the first element of `params` when `params` is an array. It reads no admin credentials from a `params` member that is an object.

#### The version of a batch

An array is served at one version.

- An array is served at version 3 when an entry names, at its top level, a version of 3 or above that the server serves.
- An entry names its version at its own top level only. When an entry has an `api_version` member in its `params` (an object, or the first element of an array), with any value, the server refuses the whole array with `Batch entry names api_version in params`.
- An entry that names no version gets the version of the array.
- Each entry that names a version that the server serves must name the version of the array, or the server refuses the whole array.
- An entry that names a version that the server does not serve does not cause a refusal of the array. It gets `-32606` and `invalid_API_version` in its position, with its own `id`.

#### An array that is refused as a whole

The refusal of a whole array is one error object with `"id": null`, at HTTP 400, at every API version. The server makes these checks in this order:

| Order | Array                                                                  | `error.code` | `error.message`       | `error.data`                              |
| ----- | ---------------------------------------------------------------------- | ------------ | --------------------- | ----------------------------------------- |
| 1     | `[]`                                                                   | `-32600`     | `Invalid Request`     | `Request is empty`                        |
| 2     | More than 100 entries                                                  | `-32600`     | `Invalid Request`     | `Batch has too many entries`              |
| 3     | No entry is a JSON object, such as `[1,2,3]`                           | see below    |                       |                                           |
| 4     | An entry has an `api_version` member in its `params`                   | `-32600`     | `Invalid Request`     | `Batch entry names api_version in params` |
| 5     | One entry or more names a version, and the server serves none of those | `-32606`     | `invalid_API_version` | none                                      |
| 6     | No entry names a version of 3 or above that the server serves          | `-32600`     | `Invalid Request`     | `Batch requires API version 3 or above`   |
| 7     | Two entries name different versions that the server serves             | `-32600`     | `Invalid Request`     | `Batch entries name different versions`   |

The server makes checks 1 and 2 before it reads an entry. For check 3 the reply is an array, at HTTP 400, with one `-32600` object for each entry. Each object has `Request is not a JSON object` in `error.data` and `"id": null`. Check 5 is the reply to a version 3 array where `[beta_rpc_api]` is off.

#### A `"method": "batch"` request that is refused as a whole

The server makes these checks in this order, each with HTTP 400 and the reason as plain text:

1. `params` is absent or is not an array: `Malformed batch request`.
2. `params` is an empty array: `Request is empty`.
3. More than 100 entries: `Batch has too many entries`. The server makes this check before it reads an entry.

#### Entries

In an array, an entry that is not a JSON object gets `-32600`, `Invalid Request`, `Request is not a JSON object` in `error.data` and `"id": null` in its position. The other entries are served.

A batch that the server serves gets HTTP 200, whatever its entries report. The reply of an entry states its outcome: `result` or `error`, and for an error the codes described above.

Each entry that the server serves, or rejects for an error of the entry, is charged against the resource limit of the sender. A batch from a sender at the drop threshold is charged one time for the body, and gets a reply for each entry: `-32604` with `Server is overloaded` in the position of the entry. The reply has the `id` of the entry, or `null` for an `id` that the server refuses. An entry that is not a JSON object, or that names a version that the server does not serve, gets its own error. The reply array has one reply for each entry of the request.

### Subscription messages are notifications

A message that the server sends with no request, such as an event of a `subscribe` stream, is a [notification](https://www.jsonrpc.org/specification#notification) of the specification. `method` is the value that `type` has at versions 1 and 2. The other members of the event are in `params`. There is no `id` and no `type`.

```json
{
  "jsonrpc": "2.0",
  "method": "ledgerClosed",
  "params": { "ledger_index": 3, "...": "..." }
}
```

A notification keeps the members of its event, so an event of the `transactions` stream keeps its `status` member in `params`.

| Message                                                                                                                                         | `method`             |
| ----------------------------------------------------------------------------------------------------------------------------------------------- | -------------------- |
| `ledger` stream                                                                                                                                 | `ledgerClosed`       |
| A transaction of the `transactions` or `transactions_proposed` stream, of an account, a book, an MPT issuance or an `account_history_tx_stream` | `transaction`        |
| `validations` stream                                                                                                                            | `validationReceived` |
| `manifests` stream                                                                                                                              | `manifestReceived`   |
| `peer_status` stream                                                                                                                            | `peerStatusChange`   |
| `consensus` stream                                                                                                                              | `consensusPhase`     |
| `server` stream                                                                                                                                 | `serverStatus`       |
| `book_changes` stream                                                                                                                           | `bookChanges`        |
| `path_find` update                                                                                                                              | `path_find`          |

A `path_find` update is a notification too, with the method `path_find`. The `id` of the `path_find create` request is in `params`. The update has the shape of the version that its `path_find create` request named, also on a connection whose subscriptions are at a different version.

```json
{
  "jsonrpc": "2.0",
  "method": "path_find",
  "params": { "id": 7, "alternatives": ["..."], "full_reply": true }
}
```

A `path_find` update that reports an error has the error members (`error`, `error_code`, `error_message`) in `params`, and no `id`.

A subscriber named by a `url` gets no notification, at any version. The server posts each message to the URL as an `event` call. `params` is the message as an object, with its `type` member and a `seq` member that counts the messages.

```json
{
  "method": "event",
  "id": 1,
  "params": {
    "type": "ledgerClosed",
    "ledger_index": 3,
    "seq": 1,
    "...": "..."
  }
}
```

### Deviations from the specification

An item names the section that has the detail, where the document has one.

- **A request with no `id` gets a reply**, with `"id": null`. The specification sends no reply to such a request. A client that sends no `id` still gets its reply. A batch of such requests gets an array for the same reason.
- **An `id` that is a real number is echoed as the server writes a number.** `1.0` is echoed as `1`, and a real number has a maximum of 16 significant digits. Send such an `id` as a string to get the same text back.
- **An integer `id` must be from -2147483648 to 4294967295.** The server does not parse an integer outside this range. On the JSON-RPC transport it answers HTTP 400 and the plain text `Unable to parse request: ...`. On the WebSocket transport it answers the `jsonInvalid` reply. See [Replies that are not in the envelope](#replies-that-are-not-in-the-envelope). Send a larger `id`, such as a millisecond timestamp, as a string.
- **The array form of `params` has a maximum of one element.** See [Requests can have the form of the specification](#requests-can-have-the-form-of-the-specification).
- **`jsonrpc` in a request is not required and not read.** `api_version` selects the shape of the reply.
- **`api_version` is not a member that the specification defines.**
- **A WebSocket request is not a request object of the specification.** It is one flat object with the method in `command` or `method` and no `params`. See [Requests can have the form of the specification](#requests-can-have-the-form-of-the-specification).
- **`error.code` is `-32000` for each failure that a command reports.** The XRPL token and code in `error.data` identify the failure. An internal failure of a command has `-32000` with the token `internal`, so `-32603` is not used.
- **`-32700` (parse error) is not used.** A body that does not parse gets plain text. See [Replies that are not in the envelope](#replies-that-are-not-in-the-envelope).
- **`-32604`, `-32605` and `-32606` are in the range that the specification reserves.** Versions 1 and 2 report these codes for the same conditions in a `"method": "batch"` reply.
- **Some replies are not in the envelope.** They are plain text on the JSON-RPC transport. On the WebSocket transport they are the `jsonInvalid` reply and the reply of versions 1 and 2 to a version that the server does not serve. See [Replies that are not in the envelope](#replies-that-are-not-in-the-envelope).
- **A WebSocket reply has `"type": "response"`.**
- **`warning`, `warnings` and `deprecated` are at the top level of the reply**, where the specification defines no such member.
- **A batch is accepted on the JSON-RPC transport only.** A WebSocket frame that holds an array gets `jsonInvalid`.
- **A batch is served at one API version and has a maximum of 100 entries.** See [Batch requests](#batch-requests).
- **A subscriber named by a `url` gets the `event` call**, not a notification.
- **A `subscribe` that names a second `api_version` on a connection is refused.** See [Use one API version per connection](#use-one-api-version-per-connection).

### Request fields that version 3 refuses

Version 3 refuses each request field in this table. Each field has a newer name, which every API version serves. The reply is `invalidParams` (code 31, HTTP 400 for a lone JSON-RPC request), and its `message` names the field and the field to use. API versions 1 and 2 serve each field.

| Command                          | Refused                                                | Use                                |
| -------------------------------- | ------------------------------------------------------ | ---------------------------------- |
| `subscribe`, `unsubscribe`       | The stream `rt_transactions`                           | The stream `transactions_proposed` |
| `subscribe`, `unsubscribe`       | `rt_accounts`                                          | `accounts_proposed`                |
| `subscribe`, `unsubscribe`       | `both_sides` in an entry of `books`                    | `both`                             |
| `subscribe`                      | `state_now` in an entry of `books`                     | `snapshot`                         |
| `subscribe` with a `url`         | `username`                                             | `url_username`                     |
| `subscribe` with a `url`         | `password`                                             | `url_password`                     |
| `subscribe` with a `url`         | A login inside the `url`: `http://user:password@host/` | `url_username` and `url_password`  |
| Each command that reads `ledger` | `ledger`                                               | `ledger_index` or `ledger_hash`    |

The messages are:

- `Stream 'rt_transactions' is not supported. Use 'transactions_proposed'.`
- `Field 'rt_accounts' is not supported. Use 'accounts_proposed'.` The messages for `both_sides`, `state_now`, `username` and `password` have the same form.
- `Field 'url' has a login. Use 'url_username' and 'url_password'.`
- `Field 'ledger' is not supported. Use 'ledger_index' or 'ledger_hash'.`

Details:

- The server refuses a field when the request has it, also when the request has the newer name too.
- `unsubscribe` does not read `state_now` at any version, so it does not refuse it.
- A `url` has a login when the text between `//` and the next `/`, `?` or `#` has an `@`, also when no user name is before the `@`.
- `unsubscribe` accepts a `url` with a login at version 3. The text of the `url` identifies its subscriber, so this is how a client removes a subscriber that a request at version 1 or 2 made.
- A `subscribe` that names a `url` with no admin role gets `noPermission`, also when it has `username`, `password` or a login inside the `url`.
- A `subscribe` for a `url` that already has a subscriber changes the user name of that subscriber when the request has `url_username`, and its password when the request has `url_password`.
- A command reads `ledger` when, at API versions 1 and 2, it selects its ledger by `ledger`, `ledger_index` or `ledger_hash`. Examples are `account_info`, `account_objects`, `ledger`, `ledger_entry` and `ripple_path_find`. The refusal of `ledger` comes before each other check of the ledger selection. The `ledger` parameter of `ledger_cleaner` and the `ledger` member of an `account_tx` marker are other fields, and version 3 serves them.

### Modifications to `transaction_entry`

`transaction_entry` does not read the open ledger. A request that selects it, by `"ledger_index": "current"` or with no ledger field, gets `invalidParams` (code 31) with the message `Command 'transaction_entry' needs a closed ledger.`. API versions 1 and 2 answer `notYetImplemented`. ([#8491](https://github.com/XRPLF/rippled/pull/8491))

### Modifications to `amm_info`

The order of error checks has been changed to provide more specific error messages. ([#4924](https://github.com/XRPLF/rippled/pull/4924))

- **Before (API v2)**: When sending an invalid account or asset to `amm_info` while other parameters are not set as expected, the method returns a generic `rpcINVALID_PARAMS` error.
- **After (API v3)**: The same scenario returns a more specific error: `rpcISSUE_MALFORMED` for malformed assets or `rpcACT_MALFORMED` for malformed accounts.

### Modifications to `ledger_entry`

Added support for string shortcuts to look up fixed-location ledger entries using the `"index"` parameter. ([#5644](https://github.com/XRPLF/rippled/pull/5644))

In API version 3, the following string values can be used with the `"index"` parameter:

- `"index": "amendments"` - Returns the `Amendments` ledger entry
- `"index": "fee"` - Returns the `FeeSettings` ledger entry
- `"index": "nunl"` - Returns the `NegativeUNL` ledger entry
- `"index": "hashes"` - Returns the "short" `LedgerHashes` ledger entry (recent ledger hashes)

These shortcuts are only available in API version 3 and later. In API versions 1 and 2, these string values would result in an error.

#### `error_code` is the code of the reported token

`ledger_entry` names the malformed field of a request in the `error` token, for example `malformedOwner` or `malformedDirRoot`. Below API version 3 each of these errors has `error_code` 31 (`invalidParams`). From version 3 each token has its own code.

A client that matches on `error_code` 31 for `ledger_entry` must match on the token, or on the code in this table. The `error` token is the same at every version, so a client that matches on the token needs no change.

| Token                            | `error_code` below v3 | `error_code` from v3 |
| -------------------------------- | --------------------- | -------------------- |
| `malformedRequest`               | 31                    | 107                  |
| `malformedAccount`               | 31                    | 109                  |
| `malformedAddress`               | 31                    | 110                  |
| `malformedAuthorized`            | 31                    | 111                  |
| `malformedAuthorizedCredentials` | 31                    | 112                  |
| `malformedBroker`                | 31                    | 113                  |
| `malformedCurrency`              | 31                    | 114                  |
| `malformedDirRoot`               | 31                    | 115                  |
| `malformedDocumentID`            | 31                    | 116                  |
| `malformedMPTIssuanceID`         | 31                    | 117                  |
| `malformedMPTokenIssuance`       | 31                    | 118                  |
| `malformedOwner`                 | 31                    | 119                  |
| `malformedSeq`                   | 31                    | 120                  |
| `malformedSponsee`               | 31                    | 121                  |
| `malformedSponsor`               | 31                    | 122                  |

`transaction_entry` reports `malformedRequest` with code 107 from API version 3, and with no code at API versions 1 and 2.

Each code in the table has the HTTP status 400, as `invalidParams` has. `entryNotFound`, `lgrNotFound` and `unexpectedLedgerType` have their own code at every version. `ledger_entry` reports `unknownOption`, with no code, at API version 1 only.

### Errors of `submit`, `simulate`, `transaction_entry` and `ledger_accept` have a code and a message

In API version 3, each error in this table has an `error_code` and a message beside the `error` token. API versions 1 and 2 report the `error` token with no `error_code` and no message. ([#8491](https://github.com/XRPLF/rippled/pull/8491))

| Token                      | `error_code` | Message                                | Reported by          |
| -------------------------- | ------------ | -------------------------------------- | -------------------- |
| `invalidTransaction`       | 100          | `Transaction is invalid.`              | `submit`, `simulate` |
| `internalSubmit`           | 101          | `Internal error during submit.`        | `submit`             |
| `internalJson`             | 102          | `Internal error during JSON handling.` | `submit`             |
| `internalSimulate`         | 103          | `Internal error during simulate.`      | `simulate`           |
| `fieldNotFoundTransaction` | 104          | `Missing field 'tx_hash'.`             | `transaction_entry`  |
| `transactionNotFound`      | 106          | `Transaction not found.`               | `transaction_entry`  |
| `malformedRequest`         | 107          | `Request is malformed.`                | `transaction_entry`  |
| `notStandAlone`            | 108          | `Server is not running stand-alone.`   | `ledger_accept`      |
