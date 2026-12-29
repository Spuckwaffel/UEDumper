//! Reads the game from another process.
//!
//! ```no_run
//! mdk::memory::attach("Game.exe").unwrap();
//! let runtime = mdk::Runtime::new().unwrap();
//! let world = runtime.find_world();
//! ```

#![allow(non_snake_case, non_camel_case_types, non_upper_case_globals, dead_code, unused_doc_comments, unused_macros)]

#[macro_use]
mod types;
pub mod decryption;
pub mod layout;
pub mod memory;
mod packages;
mod runtime;

pub use layout::RawAddress;
pub use packages::*;
pub use runtime::Runtime;
pub use types::*;

pub(crate) use decryption::NAME_HOOKS;
