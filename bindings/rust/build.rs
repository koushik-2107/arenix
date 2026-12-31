use std::path::Path;

fn main() {
    println!("cargo:rerun-if-env-changed=ARENIX_LIB_DIR");
    if let Ok(dir) = std::env::var("ARENIX_LIB_DIR") {
        if dir.is_empty() {
            return;
        }
        let lib_dir = Path::new(&dir);
        println!("cargo:rustc-link-search=native={dir}");
        if lib_dir.join("libarenix_core.a").exists() {
            println!("cargo:rustc-link-lib=static=arenix_core");
            println!("cargo:rustc-link-lib=dylib=stdc++");
        } else {
            println!("cargo:rustc-link-lib=dylib=arenix_core");
        }
    }
}
