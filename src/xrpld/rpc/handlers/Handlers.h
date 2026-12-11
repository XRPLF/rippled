#pragma once

#include <xrpld/rpc/handlers/ledger/Ledger.h>

#include <xrpl/json/json_value.h>

namespace xrpl {

/**
 * Serves `account_objects`, which returns the ledger entries of an account.
 *
 * @param context The context of the request. `account` names the account.
 *        `type`, `deletion_blockers_only` and `sponsored` filter the entries.
 *        `limit` and `marker` page them.
 * @return The entries in `account_objects`, with a `marker` when more entries
 *         remain, or an error.
 *
 * @note An index of the owner directory that has no entry in the ledger
 *       reaches UNREACHABLE. The handler then skips that index.
 */
json::Value
doAccountObjects(rpc::JsonContext&);

/**
 * Serves `account_tx`, which returns the transactions of an account.
 *
 * @param context The context of the request. `account` names the account. The
 *        ledger fields, `forward`, `delegate`, `limit` and `marker` select the
 *        transactions, and `binary` selects their form.
 * @return The transactions in `transactions`, with a `marker` when more
 *         transactions remain, or an error. The error is `notEnabled` when the
 *         configuration does not use the transaction tables.
 *
 * @note The handler asserts that the form of the database result agrees with
 *       `binary`. A transaction of the JSON form that has no metadata reaches
 *       UNREACHABLE.
 */
json::Value
doAccountTx(rpc::JsonContext&);

/**
 * Serves `amm_info`, which returns the state of one AMM.
 *
 * @param context The context of the request. `asset` and `asset2` together, or
 *        `amm_account`, name the AMM. With `account`, the LP token balance is
 *        the balance of that account.
 * @return The pool balances, the LP token balance, the trading fee, the vote
 *         slots and the auction slot in `amm`, or an error.
 *
 * @note The handler asserts that the AMM entry has an auction slot. Without
 *       the slot, the result has no `auction_slot`.
 *
 * @note The handler also asserts that the request names the AMM in one way
 *       only: `asset` with `asset2`, or `amm_account`.
 */
json::Value
doAMMInfo(rpc::JsonContext&);

/**
 * Serves `book_offers`, which returns the offers of one order book.
 *
 * @param context The context of the request. `taker_pays` and `taker_gets` name
 *        the book. `taker`, `domain`, `limit`, `marker` and `proof` are
 *        optional.
 * @return The offers of the book, or an error. The error is `tooBusy` when the
 *         job queue has too many client jobs, and `badMarket` when the two
 *         sides of the book are the same asset.
 *
 * @note The handler reads only if `proof` is present. It gives that and
 *       `marker` to NetworkOPs::getBookPage, which reads neither. The result
 *       has no `marker`.
 */
json::Value
doBookOffers(rpc::JsonContext&);

/**
 * Serves `blacklist`, which returns the report of the resource manager on its
 * consumers.
 *
 * @param context The context of the request. `threshold`, when present, is
 *        passed to the resource manager as an integer.
 * @return The report of the resource manager.
 */
json::Value
doBlackList(rpc::JsonContext&);

/**
 * Serves `can_delete`, which reads or sets the ledger sequence up to which
 * online deletion may delete.
 *
 * @param context The context of the request. `can_delete` is a ledger sequence,
 *        a ledger hash, `never`, `always` or `now`. Without it the handler sets
 *        nothing.
 * @return The sequence in `can_delete`, or an error. The error is `notEnabled`
 *         when advisory deletion is off, and `notReady` for `now` when the
 *         last rotated sequence is 0.
 */
json::Value
doCanDelete(rpc::JsonContext&);

/**
 * Serves `channel_authorize`, which signs a claim for an amount of XRP of a
 * payment channel.
 *
 * @param context The context of the request. `channel_id` and `amount` (drops,
 *        as a string) make the claim. `secret`, or the key fields with
 *        `key_type`, give the signing key.
 * @return The signature in `signature`, or an error. The error is
 *         `notSupported` when the caller is not an admin and the configuration
 *         does not permit signing.
 *
 * @note The handler asserts that rpc::keypairForSignature gives a key pair or
 *       an error.
 */
json::Value
doChannelAuthorize(rpc::JsonContext&);

/**
 * Serves `channel_verify`, which checks the signature of a claim of a payment
 * channel.
 *
 * @param context The context of the request. `public_key` (base58 or hex),
 *        `channel_id`, `amount` (drops, as a string) and `signature` (hex) are
 *        all necessary.
 * @return The result of the check in `signature_verified`, or an error.
 */
json::Value
doChannelVerify(rpc::JsonContext&);

/**
 * Serves `connect`, which tells the overlay to connect to a peer.
 *
 * @param context The context of the request. `ip` names the peer. `port` names
 *        its port. Without `port` the default peer port applies.
 * @return A message that names the address and the port, or an error. The error
 *         is `notSynced` on a stand-alone server.
 *
 * @note When `ip` parses to an unspecified address, the handler does not call
 *       the overlay, but it returns the same message.
 */
json::Value
doConnect(rpc::JsonContext&);

/**
 * Serves `consensus_info`, which returns the consensus state of the server.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return The result of NetworkOPs::getConsensusInfo in `info`.
 */
json::Value
doConsensusInfo(rpc::JsonContext&);

/**
 * Serves `feature`, which returns the amendments that the server knows, and
 * lets an admin veto one or remove its veto.
 *
 * @param context The context of the request. `feature` names one amendment by
 *        its name or its ID. Without it the handler returns all amendments.
 *        `vetoed` sets or removes the veto of the named amendment.
 * @return All amendments in `features`, or the named amendment, each with
 *         `majority` when the validated ledger has a majority for it, or an
 *         error. The error is `badFeature` for a `feature` that is not the
 *         name of a known amendment and not a hex ID, or for an ID that the
 *         table does not hold. It is `noPermission` when a caller that is not
 *         an admin sends `vetoed`.
 *
 * @note With `vetoed` as true, AmendmentTable::veto adds an ID that the table
 *       does not hold. The handler then returns that entry and not
 *       `badFeature`.
 *
 * @note For the named amendment, `majority` is a member of the result and not
 *       a member of the amendment. In `features`, an ID that the table does
 *       not hold but that has a majority is an entry with only `majority`.
 */
json::Value
doFeature(rpc::JsonContext&);

/**
 * Serves `fee`, which returns the fee metrics of the transaction queue.
 *
 * @param context The context of the request. Its `params` are not read on
 *        success.
 * @return The sizes of the open ledger and of the queue, the fee levels in
 *         `levels` and the fees in `drops`.
 *
 * @note A result of the transaction queue that is not an object reaches
 *       UNREACHABLE. The handler then returns the parameters of the request
 *       with the error `internal`.
 */
json::Value
doFee(rpc::JsonContext&);

/**
 * Serves `fetch_info`, which returns the ledger fetch state of the server.
 *
 * @param context The context of the request. When `clear` is true, the handler
 *        first calls NetworkOPs::clearLedgerFetch.
 * @return The result of NetworkOPs::getLedgerFetchInfo in `info`, and `clear`
 *         as true when the handler cleared.
 */
json::Value
doFetchInfo(rpc::JsonContext&);

/**
 * Serves `gateway_balances`, which totals the trust line balances of an issuing
 * account.
 *
 * @param context The context of the request. `account` (or `ident`) names the
 *        account. `hotwallet` is one account or an array of accounts whose
 *        balances are reported apart.
 * @return The totals in `obligations`, `balances`, `frozen_balances`, `assets`
 *         and `locked`, or an error. The error is `invalidHotWallet` or
 *         `invalidParams` when `hotwallet` is not valid.
 *
 * @note A null entry in the iteration of the entries that the account owns
 *       reaches UNREACHABLE. The handler then skips that entry.
 */
json::Value
doGatewayBalances(rpc::JsonContext&);

/**
 * Serves `get_counts`, which returns object counts and the metrics of the
 * caches and databases of the server.
 *
 * @param context The context of the request. `min_count` is the minimum object
 *        count that getCountsJson gets. The default is 10.
 * @return The counts and the metrics.
 */
json::Value
doGetCounts(rpc::JsonContext&);

/**
 * Serves `get_aggregate_price`, which calculates the statistics of the prices
 * that a set of price oracles gives for one asset pair.
 *
 * @param context The context of the request. `oracles` (an array of `account`
 *        and `oracle_document_id`), `base_asset` and `quote_asset` are
 *        necessary. `trim` and `time_threshold` are optional.
 * @return `time`, `median`, the mean, size and standard deviation in
 *         `entire_set`, and in `trimmed_set` when `trim` is given, or an error.
 *         The error is `oracleMalformed` when `oracles` is not an array of 1
 *         to 200 elements or an element has no `account` or no
 *         `oracle_document_id`. It is `invalidParams` when an `account` or an
 *         `oracle_document_id` does not parse, and `objectNotFound` when no
 *         oracle has a price for the pair.
 */
json::Value
doGetAggregatePrice(rpc::JsonContext&);

/**
 * Serves `ledger_accept`, which calls NetworkOPs::acceptLedger on a stand-alone
 * server. The handler holds the master mutex of the application during the
 * call.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return The index of the current ledger after the call in
 *         `ledger_current_index`.
 *
 * @note On a server that is not stand-alone, the result is an object whose
 *       `error` is `notStandAlone`. It has no error code and no error message.
 */
json::Value
doLedgerAccept(rpc::JsonContext&);

/**
 * Serves `ledger_cleaner`, which gives the parameters of the request to the
 * ledger cleaner.
 *
 * @param context The context of the request. The ledger cleaner reads its
 *        `params`.
 * @return A message that the cleaner is configured.
 */
json::Value
doLedgerCleaner(rpc::JsonContext&);

/**
 * Serves `ledger_closed`, which names the closed ledger of the ledger master.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return The sequence of the closed ledger in `ledger_index` and its hash in
 *         `ledger_hash`.
 *
 * @note The handler asserts that the ledger master has a closed ledger.
 */
json::Value
doLedgerClosed(rpc::JsonContext&);

/**
 * Serves `ledger_current`, which names the current ledger of the ledger master.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return The sequence of the current ledger in `ledger_current_index`.
 */
json::Value
doLedgerCurrent(rpc::JsonContext&);

/**
 * Serves `ledger_data`, which returns the state entries of a ledger one page at
 * a time.
 *
 * @param context The context of the request. The ledger fields select the
 *        ledger. `type` filters the entries, `binary` selects their form, and
 *        `limit` and `marker` page them.
 * @return The entries in `state`, `ledger_hash` and `ledger_index`, the ledger
 *         in `ledger` when the request has no `marker`, and a `marker` when
 *         more entries remain, or an error.
 *
 * @note `limit` counts the entries that the handler scans, not the entries
 *       that agree with `type`. With `type`, a page can have fewer entries
 *       than `limit`, also none, and still have a `marker`.
 */
json::Value
doLedgerData(rpc::JsonContext&);

/**
 * Serves `ledger_entry`, which returns one entry of a ledger.
 *
 * @param context The context of the request. One parameter names the entry, by
 *        its index or by the fields of its type.
 * @return The index of the entry and the entry, as JSON or as a blob when
 *         `binary` is true, or an error.
 *
 * @note For API version 1, when the request names no entry, the result has
 *       `error` as `unknownOption`. It has no error code and no error message.
 */
json::Value
doLedgerEntry(rpc::JsonContext&);

/**
 * Serves `ledger_header`, which returns the header of a ledger.
 *
 * @param context The context of the request. The ledger fields select the
 *        ledger.
 * @return The serialized header as hex in `ledger_data` and the JSON that
 *         addJson adds for the ledger, or the error of rpc::lookupLedger.
 *
 * @note The handler table has `ledger_header` for API version 1 only.
 */
json::Value
doLedgerHeader(rpc::JsonContext&);

/**
 * Serves `ledger_request`, which finds a ledger or asks the server to get it.
 * See rpc::getOrAcquireLedger.
 *
 * @param context The context of the request. The ledger fields select the
 *        ledger.
 * @return `ledger_index` and the JSON that addJson adds for the ledger, or the
 *         JSON that rpc::getOrAcquireLedger gives when it has no ledger.
 */
json::Value
doLedgerRequest(rpc::JsonContext&);

/**
 * Serves `log_level`, which reads or sets the severity thresholds of the logs.
 *
 * @param context The context of the request. Without `severity` the handler
 *        reads. With `severity` it sets the threshold of the partition that
 *        `partition` names, or the base threshold when `partition` is absent or
 *        is `base`.
 * @return The base threshold and the threshold of each partition in `levels`
 *         after a read, an empty object after a set, or `invalidParams` when
 *         `severity` or `partition` is not valid.
 */
json::Value
doLogLevel(rpc::JsonContext&);

/**
 * Serves `logrotate`, which rotates the performance log and the log file.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return The message that Logs::rotate gives.
 */
json::Value
doLogRotate(rpc::JsonContext&);

/**
 * Serves `manifest`, which returns the manifest of a validator key.
 *
 * @param context The context of the request. `public_key` is the master key or
 *        the ephemeral key of the validator, as a base58 node public key.
 * @return `requested`, and when the server has a signing key for the validator,
 *         `details` and (when the server has the manifest) `manifest` in
 *         base64. The object has the error `invalidParams` when the key does
 *         not parse.
 */
json::Value
doManifest(rpc::JsonContext&);

/**
 * Serves `noripple_check`, which compares the default ripple flag of an account
 * and the no ripple flags of its trust lines with the role of the account.
 *
 * @param context The context of the request. `account` names the account and
 *        `role` is `gateway` or `user`. `transactions` asks for the
 *        transactions that correct the problems, and `limit` limits the trust
 *        lines that the handler reports a problem for.
 * @return The problems in `problems`, and the transactions in `transactions`
 *         when the request asks for them, or an error.
 *
 * @note A null entry in the iteration of the entries that the account owns
 *       reaches UNREACHABLE. The handler then skips that entry.
 */
json::Value
doNoRippleCheck(rpc::JsonContext&);

/**
 * Serves `owner_info`, which returns the result of NetworkOPs::getOwnerInfo for
 * an account.
 *
 * @param context The context of the request. `account` (or `ident`) names the
 *        account.
 * @return The result for the closed ledger in `accepted` and for the current
 *         ledger in `current`. Each of the two is an `actMalformed` error
 *         object when the account does not parse. The result is an error when
 *         the request names no account.
 *
 * @note An account that does not parse gives no error at the top level of the
 *       result. The two members hold the error.
 */
json::Value
doOwnerInfo(rpc::JsonContext&);

/**
 * Serves `path_find`. `create` opens a path request that sends its updates to
 * the connection and replaces the open request, `close` ends the open request
 * of the connection, and `status` reports it.
 *
 * @param context The request and its connection.
 * @return The result of the subcommand, or an error object.
 */
json::Value
doPathFind(rpc::JsonContext&);

/**
 * Declares a function with the signature of the RPC handlers.
 *
 * @param context The context of the request.
 * @return Not applicable, because the function has no definition.
 *
 * @note The function has no definition and no entry in the handler table. Code
 *       that calls it does not link.
 */
json::Value
doPause(rpc::JsonContext&);

/**
 * Serves `peers`, which returns the peers of the server and the other nodes of
 * its cluster.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return The peers in `peers` and the cluster nodes in `cluster`. API version
 *         1 adds `sanity` to a peer whose `track` is `diverged` or `unknown`.
 */
json::Value
doPeers(rpc::JsonContext&);

/**
 * Serves `ping`.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return An object with `role` for an admin, identified or proxied caller,
 *         and with `username` and `ip` when the role and the headers give them.
 *         For each role, the object also has `unlimited` as true when the
 *         request has a subscriber and the consumer of that subscriber is
 *         unlimited. Without these members the object is empty.
 *
 * @note The handler adds `unlimited` only from the subscriber of the request.
 *       A request that has no subscriber gets no `unlimited`.
 */
json::Value
doPing(rpc::JsonContext const&);

/**
 * Serves `print`, which writes the property stream of the application as JSON.
 *
 * @param context The context of the request. When the first element of the
 *        array `params` is a string, the handler gives it to the `write`
 *        function of the application as the path.
 * @return The JSON of the property stream.
 */
json::Value
doPrint(rpc::JsonContext&);

/**
 * Serves `random`, which makes a random number of 256 bits.
 *
 * @param context The context of the request.
 * @return The number as hex in `random`, or the error `internal` when the
 *         generator throws.
 *
 * @note The handler does not read @p context.
 */
json::Value
doRandom(rpc::JsonContext const&);

/**
 * Declares a function with the signature of the RPC handlers.
 *
 * @param context The context of the request.
 * @return Not applicable, because the function has no definition.
 *
 * @note The function has no definition and no entry in the handler table. Code
 *       that calls it does not link.
 */
json::Value
doResume(rpc::JsonContext&);

/**
 * Serves `peer_reservations_add`, which adds a peer reservation or replaces the
 * reservation of the same node.
 *
 * @param context The context of the request. `public_key` is the base58 node
 *        public key. `description` is optional.
 * @return An object with the replaced reservation in `previous` when there was
 *         one, or an error.
 */
json::Value
doPeerReservationsAdd(rpc::JsonContext&);

/**
 * Serves `peer_reservations_del`, which removes a peer reservation.
 *
 * @param context The context of the request. `public_key` is the base58 node
 *        public key.
 * @return An object with the removed reservation in `previous` when there was
 *         one, or an error.
 */
json::Value
doPeerReservationsDel(rpc::JsonContext&);

/**
 * Serves `peer_reservations_list`, which returns the peer reservations.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return The reservations in the array `reservations`.
 */
json::Value
doPeerReservationsList(rpc::JsonContext&);

/**
 * Serves `ripple_path_find`, which finds payment paths one time.
 *
 * @param context The context of the request. It has the fields of the path
 *        request, and optionally the ledger fields.
 * @return The result of the path search, or an error. The error is
 *         `notSupported` when the configuration disables path search,
 *         `noNetwork` (API version 1) or `notSynced` when the validated ledger
 *         is too old, and `tooBusy` when the server does not permit one more
 *         legacy path search.
 *
 * @note When the request names no ledger and the server is not stand-alone, the
 *       handler starts a path request and suspends its coroutine until the
 *       request completes.
 */
json::Value
doRipplePathFind(rpc::JsonContext&);

/**
 * Serves `server_definitions`, which returns the protocol definitions of the
 * server.
 *
 * @param context The context of the request. `hash`, when present, is the hash
 *        of the definitions that the caller has.
 * @return The definitions, or only `hash` when `hash` matches the hash of the
 *         definitions, or an error when `hash` is not a hex string of 256 bits.
 */
json::Value
doServerDefinitions(rpc::JsonContext&);

/**
 * Serves `server_info`, which returns the state of the server in the form for
 * human readers.
 *
 * @param context The context of the request. When `counters` is true, the
 *        result includes the counters.
 * @return The result of NetworkOPs::getServerInfo in `info`.
 */
json::Value
doServerInfo(rpc::JsonContext&);  // for humans

/**
 * Serves `server_state`, which returns the state of the server in the form for
 * programs.
 *
 * @param context The context of the request. When `counters` is true, the
 *        result includes the counters.
 * @return The result of NetworkOPs::getServerInfo in `state`.
 */
json::Value
doServerState(rpc::JsonContext&);  // for machines

/**
 * Serves `sign`, which signs a transaction. See rpc::transactionSign.
 *
 * @param context The context of the request. It has the transaction and the
 *        signing secret.
 * @return The result of rpc::transactionSign with a `deprecated` message, or
 *         the error `notSupported` when the caller is not an admin and the
 *         configuration does not permit signing.
 */
json::Value
doSign(rpc::JsonContext&);

/**
 * Serves `sign_for`, which adds one signature to a multi-signed transaction.
 * See rpc::transactionSignFor.
 *
 * @param context The context of the request. It has the transaction, the
 *        signing account and the signing secret.
 * @return The result of rpc::transactionSignFor with a `deprecated` message, or
 *         the error `notSupported` when the caller is not an admin and the
 *         configuration does not permit signing.
 */
json::Value
doSignFor(rpc::JsonContext&);

/**
 * Serves `simulate`, which applies a transaction to a copy of the open ledger
 * as a dry run. The handler fills the fields that the transaction does not
 * have, for example `Fee` and `Sequence`.
 *
 * @param context The context of the request. `tx_blob` or `tx_json` gives the
 *        transaction. `binary` selects the form of the result.
 * @return `applied`, `ledger_index`, the engine result, the metadata and the
 *         transaction, or an error. The error is `invalidParams` when the
 *         request has `secret`, `seed`, `seed_hex` or `passphrase`, or when the
 *         transaction has the tfInnerBatchTxn flag. It is `notImpl` for a
 *         Batch transaction, and `noPermission` when the transaction has
 *         `Bytecode` or `Gas` and the caller is not an admin.
 *
 * @note When the transaction object cannot be made, or when the simulation
 *       throws, the result is an object whose `error` is `invalidTransaction`
 *       or `internalSimulate`, with the text of the exception in
 *       `error_exception`. It has no error code and no error message.
 */
json::Value
doSimulate(rpc::JsonContext&);

/**
 * Serves `stop`, which signals the application to stop.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return A message that the server stops.
 */
json::Value
doStop(rpc::JsonContext&);

/**
 * Serves `submit`. With `tx_blob`, the handler checks the signed transaction
 * and gives it to NetworkOPs::processTransaction. Without `tx_blob`, the
 * handler signs and submits `tx_json` through rpc::transactionSubmit.
 *
 * @param context The context of the request. `tx_blob` is the signed
 *        transaction as hex. Without it, the request has `tx_json` and the
 *        signing secret. `fail_hard` is optional and must be a boolean.
 * @return With `tx_blob`: `tx_json`, `tx_blob`, the engine result and the
 *         submit flags, or an error. The error is `invalidParams` when
 *         `tx_blob` is not hex or is empty, and `invalidTransaction` when the
 *         transaction does not parse or fails the local checks. Without
 *         `tx_blob`: the result of rpc::transactionSubmit with a `deprecated`
 *         message, or the error `notSupported` when the caller is not an admin
 *         and the configuration does not permit signing.
 *
 * @note When the result of the transaction is temUNCERTAIN, the result has
 *       only `tx_json` and `tx_blob`.
 */
json::Value
doSubmit(rpc::JsonContext&);

/**
 * Serves `submit_multisigned`, which submits a multi-signed transaction. See
 * rpc::transactionSubmitMultiSigned.
 *
 * @param context The context of the request. `tx_json` has the transaction with
 *        its signers. `fail_hard` is optional.
 * @return The result of rpc::transactionSubmitMultiSigned.
 */
json::Value
doSubmitMultiSigned(rpc::JsonContext&);

/**
 * Serves `subscribe`, which adds subscriptions to the connection of the
 * request, or to the RPC subscriber of `url`. The handler makes that subscriber
 * when the server does not have one for the url.
 *
 * @param context The context of the request. `streams`, `accounts`,
 *        `accounts_proposed`, `account_history_tx_stream`, `books` and
 *        `mpt_issuances` name the subscriptions. `url`, with `url_username` and
 *        `url_password`, names an RPC subscriber.
 * @return An object with the data that each new subscription gives, for
 *         example the offers of a book that asks for a snapshot, or an error.
 *         The error is `invalidParams` when the request has no connection and
 *         no `url`, and `noPermission` when a caller that is not an admin sends
 *         `url` or asks for the `peer_status` stream.
 *
 * @note When the server has a subscriber for `url`, the handler does not use
 *       `url_username` and `url_password`. It changes the credentials of that
 *       subscriber only from `username` and `password`.
 *
 * @note An error for one stream does not remove the subscriptions to the
 *       streams before it in the array.
 */
json::Value
doSubscribe(rpc::JsonContext&);

/**
 * Serves `tx`, which returns one transaction.
 *
 * @param context The context of the request. `transaction` (the hash) or `ctid`
 *        names the transaction, not the two together. `binary` selects the
 *        form. `min_ledger` and `max_ledger` limit the search.
 * @return The transaction, its metadata and `validated`, or an error. The error
 *         is `notEnabled` when the configuration does not use the transaction
 *         tables, `notImpl` when the hash does not parse, `wrongNetwork` when
 *         the `ctid` is of a different network, and `invalidLgrRange` or
 *         `invalidParams` when the parameters are not valid.
 *
 * @note A `transaction` that is not the hex of 256 bits gives the error
 *       `notImpl`, not `invalidParams`.
 *
 * @note The handler asserts that `binary` is true when the metadata of the
 *       database result is a blob.
 */
json::Value
doTxJson(rpc::JsonContext&);

/**
 * Serves `tx_history`, which returns transactions from the transaction
 * database.
 *
 * @param context The context of the request. `start` is the index that the
 *        handler gives to RelationalDatabase::getTxHistory.
 * @return `index` and the transactions in `txs`, or an error. The error is
 *         `notEnabled` when the configuration does not use the transaction
 *         tables, `invalidParams` when `start` is absent, and `noPermission`
 *         when `start` is above 10000 and the role is not unlimited.
 *
 * @note When the database gives no transaction, `txs` is null and not an
 *       empty array.
 *
 * @note The handler table has `tx_history` for API version 1 only.
 */
json::Value
doTxHistory(rpc::JsonContext&);

/**
 * Serves `tx_reduce_relay`, which returns the transaction relay metrics of the
 * overlay.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return The result of Overlay::txMetrics.
 */
json::Value
doTxReduceRelay(rpc::JsonContext&);

/**
 * Serves `unl_list`, which returns the listed validators.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return An object whose `unl` has `pubkey_validator` and `trusted` for each
 *         listed validator.
 *
 * @note When no validator is listed, `unl` is null and not an empty array.
 */
json::Value
doUnlList(rpc::JsonContext&);

/**
 * Serves `unsubscribe`, which removes subscriptions from the connection of the
 * request, or from the RPC subscriber of `url`. With `url`, the handler then
 * calls NetworkOPs::tryRemoveRpcSub for the url.
 *
 * @param context The context of the request. `streams`, `accounts`,
 *        `accounts_proposed`, `account_history_tx_stream`, `books` and
 *        `mpt_issuances` name the subscriptions. `url` names an RPC subscriber.
 * @return An empty object, or an error. The error is `invalidParams` when the
 *         request has no connection and no `url`, and `noPermission` when a
 *         caller that is not an admin sends `url`.
 *
 * @note When the server has no subscriber for `url`, the result is an empty
 *       object and the handler does not read the other parameters.
 */
json::Value
doUnsubscribe(rpc::JsonContext&);

/**
 * Serves `validation_create`, which makes the validation keys of a seed.
 *
 * @param context The context of the request. `secret` names the seed. Without
 *        it the seed is random.
 * @return The keys and the seed, or the error `badSeed` when `secret` is not a
 *         seed.
 */
json::Value
doValidationCreate(rpc::JsonContext const&);

/**
 * Serves `wallet_propose`, which makes the keys of an account from a seed.
 *
 * @param context The context of the request. See walletPropose for its
 *        parameters.
 * @return The keys and the seed, or an error.
 */
json::Value
doWalletPropose(rpc::JsonContext const&);

/**
 * Serves `validators`, which returns the state of the validator list.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return The result of ValidatorList::getJson.
 */
json::Value
doValidators(rpc::JsonContext&);

/**
 * Serves `validator_list_sites`, which returns the state of the validator list
 * sites.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return The result of ValidatorSite::getJson.
 */
json::Value
doValidatorListSites(rpc::JsonContext&);

/**
 * Serves `validator_info`, which returns the validation keys of the server.
 *
 * @param context The context of the request. Its `params` are not read.
 * @return `master_key`, and when the validation key is an ephemeral key,
 *         `ephemeral_key` and the `manifest`, `seq` and `domain` that the
 *         server has. The result is an error when the server has no validation
 *         key.
 */
json::Value
doValidatorInfo(rpc::JsonContext&);

/**
 * Serves `vault_info`, which returns one vault and its share issuance.
 *
 * @param context The context of the request. `vault_id`, or `owner` and `seq`
 *        together, name the vault. The ledger fields select the ledger.
 * @return The vault in `vault` with the issuance in its `shares`, or an error.
 *         The error is `entryNotFound` when the ledger does not have the vault
 *         or the issuance.
 */
json::Value
doVaultInfo(rpc::JsonContext const&);
}  // namespace xrpl
