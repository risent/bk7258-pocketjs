//! High-level `PocketApp` runner that wires `StaticPackage`, `Rgb565Display`,
//! and `QuickJsGuest` into PocketJS's `pocket_runtime`, runs the tick loop, and
//! tracks live FPS / render latency.

extern crate alloc;

use alloc::boxed::Box;
use alloc::string::String;
use core::ffi::c_void;

use crate::display::{PanelSink, Rgb565Display};
use crate::ffi::{
    pocket_profile_display, pocket_profile_facts, pocket_runtime, pocket_runtime_add_display,
    pocket_runtime_boot, pocket_runtime_config, pocket_runtime_create, pocket_runtime_destroy,
    pocket_runtime_set_guest, pocket_runtime_set_package_source, pocket_runtime_tick,
    POCKET_RENDERER_SOFTWARE, POCKET_STATUS_OK,
};
use crate::guest::QuickJsGuest;
use crate::package::StaticPackage;

/// Target display/profile metadata exported by `pocket host export`.
#[derive(Clone, Copy)]
pub struct ProfileSpec {
    pub id: &'static str,
    pub host_abi: u32,
    pub profile_hash: [u8; 32],
    pub width: u32,
    pub height: u32,
    pub tick_hz: u32,
    pub cadences: &'static [u32],
    pub capabilities: &'static str,
    pub presentations: &'static str,
    pub animation: &'static str,
}

#[derive(Clone, Copy, Default)]
pub struct RuntimeMetrics {
    pub frame_count: u32,
    pub fps: u32,
    pub render_us: u32,
    pub qjs_heap_used: usize,
}

pub struct PocketRunner<S: PanelSink> {
    runtime: *mut pocket_runtime,
    _package: Box<StaticPackage>,
    display: Box<Rgb565Display<S>>,
    guest: QuickJsGuest,
    _profile_disp: Box<pocket_profile_display>,
    _profile_facts: Box<pocket_profile_facts>,
    _logical: Box<[u32; 2]>,
    tick_hz: u32,
    metrics: RuntimeMetrics,
}

impl<S: PanelSink> PocketRunner<S> {
    pub fn boot(
        profile: ProfileSpec,
        package: StaticPackage,
        display: Box<Rgb565Display<S>>,
        guest: QuickJsGuest,
        heap_limit: usize,
    ) -> Result<Self, (i32, String)> {
        let logical = Box::new([profile.width, profile.height]);
        let profile_disp = Box::new(pocket_profile_display {
            struct_size: core::mem::size_of::<pocket_profile_display>(),
            physical: [profile.width, profile.height],
            logical: logical.as_ptr(),
            logical_count: 1,
            raster_density: 1,
        });
        let profile_facts = Box::new(pocket_profile_facts {
            struct_size: core::mem::size_of::<pocket_profile_facts>(),
            id: profile.id.as_ptr(),
            id_length: profile.id.len(),
            tick_hz: profile.tick_hz,
            input_classes: 0,
            display: &*profile_disp as *const pocket_profile_display,
            auxiliary: core::ptr::null(),
            dynamic_viewport: core::ptr::null(),
            cadences: profile.cadences.as_ptr(),
            cadence_count: profile.cadences.len(),
            capabilities: profile.capabilities.as_ptr(),
            capabilities_length: profile.capabilities.len(),
            presentations: profile.presentations.as_ptr(),
            presentations_length: profile.presentations.len(),
            animation: profile.animation.as_ptr(),
            animation_length: profile.animation.len(),
        });

        let rt_cfg = pocket_runtime_config {
            struct_size: core::mem::size_of::<pocket_runtime_config>(),
            profile_hash: profile.profile_hash,
            host_abi: profile.host_abi,
            tick_hz: profile.tick_hz,
            heap_limit,
            frame_buffer_budget: display.budget_bytes(),
            profile: &*profile_facts as *const pocket_profile_facts,
        };

        let runtime = unsafe { pocket_runtime_create(&rt_cfg) };
        if runtime.is_null() {
            return Err((-10, String::from("pocket_runtime_create failed")));
        }

        let mut pkg_box = Box::new(package);
        let mut disp_box = display;

        let mut st = unsafe {
            pocket_runtime_set_guest(runtime, guest.vtable(), guest.raw_ptr() as *mut c_void)
        };
        if st == POCKET_STATUS_OK {
            st = unsafe {
                pocket_runtime_set_package_source(
                    runtime,
                    StaticPackage::vtable(),
                    (&mut *pkg_box as *mut StaticPackage) as *mut c_void,
                )
            };
        }
        if st == POCKET_STATUS_OK {
            st = unsafe {
                pocket_runtime_add_display(
                    runtime,
                    Rgb565Display::<S>::vtable(),
                    (&mut *disp_box as *mut Rgb565Display<S>) as *mut c_void,
                    POCKET_RENDERER_SOFTWARE,
                )
            };
        }
        if st == POCKET_STATUS_OK {
            st = unsafe { pocket_runtime_boot(runtime) };
        }
        if st != POCKET_STATUS_OK {
            let msg = String::from(guest.error_str());
            unsafe { pocket_runtime_destroy(runtime) };
            return Err((st, msg));
        }

        Ok(Self {
            runtime,
            _package: pkg_box,
            display: disp_box,
            guest,
            _profile_disp: profile_disp,
            _profile_facts: profile_facts,
            _logical: logical,
            tick_hz: profile.tick_hz,
            metrics: RuntimeMetrics::default(),
        })
    }

    pub fn tick(&mut self) -> Result<(), i32> {
        let st = unsafe { pocket_runtime_tick(self.runtime) };
        if st != POCKET_STATUS_OK {
            return Err(st);
        }
        self.metrics.frame_count = self.metrics.frame_count.wrapping_add(1);
        self.metrics.qjs_heap_used = self.guest.heap_used();
        Ok(())
    }

    pub fn display(&self) -> &Rgb565Display<S> {
        &self.display
    }

    pub fn display_mut(&mut self) -> &mut Rgb565Display<S> {
        &mut self.display
    }

    pub fn guest(&self) -> &QuickJsGuest {
        &self.guest
    }

    pub fn metrics(&self) -> RuntimeMetrics {
        self.metrics
    }

    pub fn tick_ms(&self) -> u32 {
        1000u32
            .checked_div(self.tick_hz)
            .map_or(100, |ms| ms.max(10))
    }
}

impl<S: PanelSink> Drop for PocketRunner<S> {
    fn drop(&mut self) {
        if !self.runtime.is_null() {
            unsafe { pocket_runtime_destroy(self.runtime) };
            self.runtime = core::ptr::null_mut();
        }
    }
}
