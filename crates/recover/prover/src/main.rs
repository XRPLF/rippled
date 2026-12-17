#![cfg_attr(coverage_nightly, feature(coverage_attribute))]

//! `recover-prove`: makes the seed proof that a QuantumRecover transaction
//! carries in `ZKProof`.
//!
//! ```text
//! recover-prove --seed-file <path> --key-type <secp256k1|ed25519>
//!               --owner <r...> --account <r...> --sequence <n> --network-id <n>
//!               --out <file> [--fixture <composite|groth16|fake|exit-code>]
//! recover-prove image-id
//! ```
//!
//! The seed file holds one line: a base58 family seed (`s...`), a family seed
//! as 32 hex digits, or a 32-byte Ed25519 secret as 64 hex digits. The secret
//! is read from a file and never from an argument, because other users of a
//! host can read the arguments of a process.
//!
//! `--owner` is the account to recover, `--account` is the new account that
//! sends the transaction, and `--sequence` is the `Sequence` of that
//! transaction, or its `TicketSequence` when it has one.
//!
//! `--fixture` makes a receipt that the verifier must refuse, for its tests.

use anyhow::{Context, Result, bail, ensure};
use recover_methods::{RECOVER_GUEST_ELF, RECOVER_GUEST_ID};
use risc0_zkvm::{
    ExecutorEnv, ExitCode, InnerReceipt, MaybePruned, ProverOpts, default_prover, sha::Digest,
};
use sha2::{Digest as _, Sha512};
use std::{collections::HashMap, time::Instant};

/// The 22 bytes that start the binding message.
const BINDING_PREFIX: &[u8] = b"XRPL-QuantumRecover-v1";

/// The base58 version bytes of an AccountID and of a family seed.
const ACCOUNT_VERSION: u8 = 0x00;
const SEED_VERSION: u8 = 0x21;

/// The first input byte of the derivation program: how it reads the witness.
#[derive(Clone, Copy)]
enum WitnessForm {
    Secp256k1Seed = 0,
    Ed25519Seed = 1,
    Ed25519Secret = 2,
}

/// The receipt to make.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Kind {
    /// The proof that the verifier accepts.
    Succinct,
    Composite,
    Groth16,
    /// A development-mode receipt. Needs `RISC0_DEV_MODE=1`.
    Fake,
    /// A succinct receipt whose claim is changed to the exit code 1 after the
    /// proof. The vendor's prover makes no receipt of a run that panics, and
    /// the program has no other way to end with a non-zero exit code.
    ExitCode,
}

fn main() -> Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args == ["image-id"] {
        println!("{}", Digest::from(RECOVER_GUEST_ID));
        return Ok(());
    }
    let options = parse_options(&args)?;
    let option = |name: &str| {
        options
            .get(name)
            .copied()
            .with_context(|| format!("--{name} is missing"))
    };

    let kind = match options.get("fixture").copied() {
        None => Kind::Succinct,
        Some("composite") => Kind::Composite,
        Some("groth16") => Kind::Groth16,
        Some("fake") => Kind::Fake,
        Some("exit-code") => Kind::ExitCode,
        Some(other) => bail!("unknown --fixture {other}"),
    };
    let seed_path = option("seed-file")?;
    let seed_text = std::fs::read_to_string(seed_path)
        .with_context(|| format!("cannot read the seed file {seed_path}"))?;
    let (form, witness) = parse_witness(seed_text.trim(), option("key-type")?)?;
    let binding = binding(
        option("network-id")?.parse().context("--network-id")?,
        &decode_account(option("owner")?).context("--owner")?,
        &decode_account(option("account")?).context("--account")?,
        option("sequence")?.parse().context("--sequence")?,
    );
    let out = option("out")?;

    // With `RISC0_DEV_MODE` set the prover returns a receipt that proves
    // nothing, whatever kind is asked for.
    let dev_mode = ProverOpts::default().dev_mode();
    ensure!(
        dev_mode == (kind == Kind::Fake),
        "RISC0_DEV_MODE must be set for --fixture fake and unset for each other proof"
    );

    let mut input = vec![form as u8];
    input.extend_from_slice(&witness);
    input.extend_from_slice(&binding);
    let env = ExecutorEnv::builder().write_slice(&input).build()?;
    let opts = match kind {
        Kind::Succinct | Kind::Fake | Kind::ExitCode => ProverOpts::succinct(),
        Kind::Composite => ProverOpts::composite(),
        Kind::Groth16 => ProverOpts::groth16(),
    };

    let start = Instant::now();
    let mut receipt = default_prover()
        .prove_with_opts(env, RECOVER_GUEST_ELF, &opts)
        .context("the prover failed")?
        .receipt;
    let seconds = start.elapsed().as_secs_f64();

    let made = match (&mut receipt.inner, kind) {
        (InnerReceipt::Succinct(_), Kind::Succinct) => "succinct",
        (InnerReceipt::Succinct(inner), Kind::ExitCode) => {
            let MaybePruned::Value(claim) = &mut inner.claim else {
                bail!("the prover returned a receipt with no claim");
            };
            claim.exit_code = ExitCode::Halted(1);
            "succinct, exit code changed to 1"
        }
        (InnerReceipt::Composite(_), Kind::Composite) => "composite",
        (InnerReceipt::Groth16(_), Kind::Groth16) => "groth16",
        (InnerReceipt::Fake(_), Kind::Fake) => "fake",
        _ => bail!("the prover returned a receipt of another kind"),
    };
    let bytes = bincode::serialize(&receipt)?;
    std::fs::write(out, &bytes).with_context(|| format!("cannot write {out}"))?;

    println!("binding={}", hex::encode_upper(binding));
    println!("image_id={}", Digest::from(RECOVER_GUEST_ID));
    println!("kind={made}");
    println!("journal={}", hex::encode_upper(&receipt.journal.bytes));
    println!("receipt_bytes={}", bytes.len());
    println!("prove_seconds={seconds:.3}");
    Ok(())
}

/// The `--name value` pairs of the command line.
fn parse_options(args: &[String]) -> Result<HashMap<&str, &str>> {
    let mut options = HashMap::new();
    for pair in args.chunks(2) {
        let [name, value] = pair else {
            bail!("{} has no value", pair[0]);
        };
        let name = name
            .strip_prefix("--")
            .with_context(|| format!("unexpected argument {name}"))?;
        ensure!(
            options.insert(name, value.as_str()).is_none(),
            "--{name} is given twice"
        );
    }
    Ok(options)
}

/// The witness in `text`, and the form the program reads it in.
fn parse_witness(text: &str, key_type: &str) -> Result<(WitnessForm, Vec<u8>)> {
    let bytes = match text.len() {
        32 | 64 => hex::decode(text).context("the seed file is not hex")?,
        _ => decode_base58(text, SEED_VERSION, 16).context("the seed file is not a family seed")?,
    };
    let form = match (key_type, bytes.len()) {
        ("secp256k1", 16) => WitnessForm::Secp256k1Seed,
        ("ed25519", 16) => WitnessForm::Ed25519Seed,
        ("ed25519", 32) => WitnessForm::Ed25519Secret,
        ("secp256k1", 32) => bail!("a secp256k1 key that came from no seed cannot be proven"),
        _ => bail!("--key-type is secp256k1 or ed25519"),
    };
    Ok((form, bytes))
}

fn decode_account(address: &str) -> Result<[u8; 20]> {
    let bytes = decode_base58(address, ACCOUNT_VERSION, 20)?;
    Ok(bytes.try_into().expect("decode_base58 checked the length"))
}

/// The `length` payload bytes of an XRPL base58 string with a checksum.
fn decode_base58(text: &str, version: u8, length: usize) -> Result<Vec<u8>> {
    let mut bytes = bs58::decode(text)
        .with_alphabet(bs58::Alphabet::RIPPLE)
        .with_check(Some(version))
        .into_vec()?;
    ensure!(bytes.len() == 1 + length, "expected {length} bytes");
    bytes.remove(0);
    Ok(bytes)
}

/// The 32 bytes that tie a proof to one transaction: SHA-512-half of the
/// prefix, the network ID, the owner, the sending account and its sequence.
/// The server computes the same bytes from the transaction.
fn binding(network_id: u32, owner: &[u8; 20], account: &[u8; 20], sequence: u32) -> [u8; 32] {
    let hash = Sha512::new()
        .chain_update(BINDING_PREFIX)
        .chain_update(network_id.to_be_bytes())
        .chain_update(owner)
        .chain_update(account)
        .chain_update(sequence.to_be_bytes())
        .finalize();
    let mut half = [0u8; 32];
    half.copy_from_slice(&hash[..32]);
    half
}

#[cfg(test)]
#[cfg_attr(coverage_nightly, coverage(off))]
mod tests {
    use super::*;

    // The first `b_vectors` entry of the plan store's `recovery-vectors.json`,
    // computed there with Python's hashlib.
    #[test]
    fn binding_matches_the_independent_vector() {
        let owner = decode_account("rHb9CJAWyB4rj91VRWn96DkukG4bwdtyTh").unwrap();
        let account = decode_account("rhyKhUprSx9a4hNyaEkqnH6Si6Bz8rBt67").unwrap();
        assert_eq!(
            hex::encode_upper(binding(0, &owner, &account, 10)),
            "521BD411451247C984C65C3C1778DDC4C7F5492992E7424978CDE965072C4267"
        );
    }

    #[test]
    fn family_seed_decodes_to_its_16_bytes() {
        let (_, witness) = parse_witness("snoPBrXtMeMyMHUVTgbuqAfg1SUTb", "secp256k1").unwrap();
        assert_eq!(
            hex::encode_upper(witness),
            "DEDCE9CE67B451D852FD4E846FCDE31C"
        );
    }

    #[test]
    fn secp256k1_secret_without_a_seed_is_refused() {
        assert!(parse_witness(&"11".repeat(32), "secp256k1").is_err());
    }
}
