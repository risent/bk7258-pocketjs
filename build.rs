use std::env;
use std::path::PathBuf;

fn main() {
    println!("cargo:rustc-check-cfg=cfg(has_pocketjs_native)");
    println!("cargo:rerun-if-env-changed=POCKETJS_DIR");
    println!("cargo:rerun-if-env-changed=QUICKJS_DIR");
    println!("cargo:rerun-if-changed=bsp/bk7258_qjs_bridge.c");
    println!("cargo:rerun-if-changed=bsp/bk7258_qjs_compat.h");

    let target = env::var("TARGET").unwrap_or_default();
    let is_arm = target.starts_with("thumbv8m");

    let pocketjs_dir = env::var("POCKETJS_DIR").ok().map(PathBuf::from);
    let quickjs_dir = env::var("QUICKJS_DIR").ok().map(PathBuf::from);

    let (Some(pjs), Some(qjs)) = (pocketjs_dir, quickjs_dir) else {
        // Allow `cargo check` and pure-Rust host tests without external C trees.
        return;
    };

    let mut build = cc::Build::new();
    build
        .include(pjs.join("contracts/generated"))
        .include(pjs.join("engine/guest-quickjs/include"))
        .include(pjs.join("engine/guest-quickjs/src"))
        .include(&qjs)
        .include("bsp")
        .file("bsp/bk7258_qjs_bridge.c")
        .file(pjs.join("engine/guest-quickjs/src/guest.c"))
        .file(qjs.join("quickjs.c"))
        .file(qjs.join("dtoa.c"))
        .file(qjs.join("libregexp.c"))
        .file(qjs.join("libunicode.c"))
        .define("CONFIG_VERSION", "\"0.14.0\"")
        .define("_GNU_SOURCE", None)
        .flag("-std=gnu11")
        .flag_if_supported("-Wno-unused-parameter")
        .flag_if_supported("-Wno-sign-compare")
        .flag_if_supported("-Wno-implicit-fallthrough")
        .flag_if_supported("-Wno-missing-field-initializers")
        .flag_if_supported("-Wno-maybe-uninitialized")
        .flag_if_supported("-Wno-format")
        .flag_if_supported("-Wno-cast-function-type");

    if is_arm {
        let compat =
            PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap()).join("bsp/bk7258_qjs_compat.h");
        build
            .define("CONFIG_ATOMICS", "0")
            .flag("-mcpu=cortex-m33+nodsp")
            .flag("-mfpu=fpv5-sp-d16")
            .flag("-mfloat-abi=hard")
            .flag("-ffunction-sections")
            .flag("-fdata-sections")
            .flag("-include")
            .flag(compat.to_str().unwrap());
    } else {
        // Host simulator: link libpocket_archive.a if already built in POCKETJS_DIR/target/release
        build.define("BK7258_HOST_SIM", "1");
        let host_lib_dir = pjs.join("target/release");
        if host_lib_dir.join("libpocket_archive.a").exists() {
            println!("cargo:rustc-link-search=native={}", host_lib_dir.display());
            println!("cargo:rustc-link-lib=static=pocket_archive");
            println!("cargo:rustc-cfg=has_pocketjs_native");
        }
    }

    build.compile("bk7258_qjs_bridge");
}
