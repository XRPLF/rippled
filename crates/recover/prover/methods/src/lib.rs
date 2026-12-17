#![cfg_attr(coverage_nightly, feature(coverage_attribute))]

//! The compiled derivation program of `crates/recover/guest`: `RECOVER_GUEST_ELF`
//! and its image ID `RECOVER_GUEST_ID`.

include!(concat!(env!("OUT_DIR"), "/methods.rs"));
