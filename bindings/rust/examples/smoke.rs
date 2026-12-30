use arenix_sys::{GrowthPolicy, Region, ResetPolicy};

fn main() {
    let mut region = Region::new_ex(
        4096,
        GrowthPolicy::Geometric2x,
        0,
        ResetPolicy::ReleaseExtraBlocks,
    )
    .expect("arenix_region_create_ex failed");
    let p = region.alloc_zeroed(64, 64).expect("alloc_zeroed failed");
    assert_eq!((p.as_ptr() as usize) % 64, 0);
    assert!(unsafe { region.try_extend(p, 64, 128) });
    let cp = region.checkpoint().expect("checkpoint failed");
    let _tmp = region.alloc(512, 16).expect("scratch alloc failed");
    assert!(region.rollback(&cp));
    let st = region.stats();
    assert_eq!(st.used_bytes, 128);
    let blocks = region.snapshot_blocks(8);
    let events = region.snapshot_events(8);
    assert_eq!(blocks.len(), 1);
    assert!(!events.is_empty());
    println!(
        "PASS: Rust FFI smoke test (used={} B, cap={} B, blocks={}, events={})",
        st.used_bytes,
        st.total_capacity,
        blocks.len(),
        events.len()
    );
    region.reset();
}
