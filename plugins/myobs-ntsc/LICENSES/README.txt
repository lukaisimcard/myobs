Third-party code in myobs-ntsc
==============================

The myobs-ntsc plugin statically links the ntsc-rs effect core and its Rust dependencies
(built from source by Cargo, see ntsc-ffi/Cargo.toml and ntsc-ffi/Cargo.lock).

ntsc-rs (crates/ntscrs), https://github.com/ntsc-rs/ntsc-rs
  commit 8cfc51014092a6dc1da5eb0217bb9ae6516b124e (v0.9.7)
  Copyright (c) valadaptive
  License: MIT OR ISC OR Apache-2.0 (any one, at your option).
  Full texts: ntsc-rs-LICENSE-MIT, ntsc-rs-LICENSE-ISC, ntsc-rs-LICENSE-APACHE-2.0

Rust crates linked into the plugin (all from crates.io):
  rayon-core, crossbeam-deque, crossbeam-epoch, crossbeam-utils  MIT OR Apache-2.0
  fearless_simd                                                   MIT OR Apache-2.0
  hifijson                                                        MIT
  num_cpus, libc                                                  MIT OR Apache-2.0
  num_enum                                                        BSD-3-Clause OR MIT OR Apache-2.0
  (build-time only: num_enum_derive, proc-macro2, quote, syn, unicode-ident, rustversion)
  The MIT and Apache-2.0 texts in this folder apply to these crates; copyright belongs to their
  respective authors as listed in each crate.

myobs (and this plugin's own C and Rust glue code) is GPL-2.0-or-later like OBS. ntsc-rs and the
dual-licensed crates are used under their MIT option, which is compatible with GPL-2.0-or-later.
