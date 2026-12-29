use arenix_sys::{GrowthPolicy, Region};

fn main() {
    let mut region = Region::new(4096, GrowthPolicy::Geometric2x, 0)
        .expect("arenix_region_create failed");
    let p = region.alloc(64, 64).expect("alloc failed");
    assert_eq!((p.as_ptr() as usize) % 64, 0);
    let cp = region.checkpoint().expect("checkpoint failed");
    let _tmp = region.alloc(512, 16).expect("scratch alloc failed");
    assert!(region.rollback(&cp));
    let st = region.stats();
    println!(
        "PASS: Rust FFI smoke test (used={} B, cap={} B, blocks={})",
        st.used_bytes, st.total_capacity, st.active_blocks
    );
    region.reset();
}
