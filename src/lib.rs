//! `bk7258-pocketjs` — Reusable `#![no_std]` Rust runtime crate for running
//! PocketJS (SolidJS + QuickJS-NG + software RGB565 rasterizer) on BK7258 CPU2
//! and host simulators (`cargo test`).

#![cfg_attr(not(feature = "host-sim"), no_std)]

extern crate alloc;

pub mod alloc_hooks;
pub mod display;
pub mod ffi;
pub mod guest;
pub mod overlay;
pub mod package;
pub mod runtime;
pub mod shm;

pub use alloc_hooks::PsramGlobalAlloc;
#[cfg(feature = "bk7258")]
pub use display::Bk7258DirectSink;
pub use display::{MemorySink, OverlayHandle, PanelSink, Rgb565Display};
pub use guest::{JsObject, QuickJsGuest};
pub use overlay::{CamFrameHeader, VideoOverlay, CAM_FRAME_MAGIC};
pub use package::StaticPackage;
pub use runtime::{PocketRunner, ProfileSpec, RuntimeMetrics};
pub use shm::ShmSlot;
