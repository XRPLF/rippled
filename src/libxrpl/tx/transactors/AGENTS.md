# AGENTS.md — transactors

Prefer a single object-level invariant over duplicating the same delta/balance check in every transactor that touches an object — e.g. one invariant asserting a Vault's pseudo-account balance and `assetsAvailable` always move together, rather than repeating that check in `VaultDeposit`, `VaultWithdraw`, `VaultClawback`, `LoanSet`, etc.

## Gating amendment-dependent code

Prefer a single amendment-enabled block and a single disabled block over scattering `rules.enabled(...)` checks through a function, even if the two blocks are similar.

When a file or function checks more than one amendment, name local enablement booleans per-amendment (e.g. `fix340Enabled` for `fixCleanup3_4_0`), not a generic `fixEnabled` — it becomes ambiguous once a second amendment is checked in the same scope.

## Checks and result codes

Put checks that need only the transaction's fields and the `Rules` in `preflight`, which can't return a `tec*` code, and checks that read the ledger in `preclaim`. Keep `doApply` for changing the ledger, and don't repeat `preclaim`'s checks there.

Choose the result class by what should happen to the transaction, as the [transaction results reference](https://xrpl.org/docs/references/protocol/transactions/transaction-results) describes.

Return the result code that describes the actual failure, and propagate a helper's `TER` unchanged. Tolerate only the specific error you expect, and never let a cleanup failure override the primary result.

Prefer an existing specific result code (`temINVALID_FLAG`, `tecPATH_DRY`, `tecNO_PERMISSION`) over a generic `temMALFORMED` or a new `tec*` code; the code space is limited.

Keep every check and result code in sync with the XLS spec. When the spec omits a protocol invariant or is wrong, fix the spec rather than silently diverging from it.

Put guards and degenerate cases inside the helper or virtual hook, so callers cannot forget them, and don't re-check in the caller what the helper already checks. When an amendment changes behaviour that several callers share, gate it inside the helper they all call.
