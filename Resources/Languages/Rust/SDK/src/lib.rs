//! Types of the game with their exact layout, for code that runs inside the game.
//! Reading a pointer reads this process's own memory, so a bad address crashes it.

#![allow(non_snake_case, non_camel_case_types, non_upper_case_globals, dead_code, unused_doc_comments, unused_macros)]

#[macro_use]
mod types;
mod layout;
pub mod memory;
mod packages;

pub use layout::RawAddress;
pub use packages::*;
pub use types::*;

pub(crate) const NAME_HOOKS: Option<&'static Hooks> = None;
