// Reference Rust implementation for Samples/WitBallistics/ballistics.wit
// Build with cargo-component or rustc --target wasm32-unknown-unknown --crate-type cdylib
#![no_std]

#[no_mangle]
pub extern "C" fn compute_damage(base_damage: f32, armor: f32, crit_mult: f32) -> f32 {
    let mitigation = 100.0_f32 / (100.0_f32 + armor);
    base_damage * mitigation * crit_mult
}

#[no_mangle]
pub extern "C" fn ballistic_height(v0: f64, sin_angle: f64, time_sec: f64, gravity: f64) -> f64 {
    (v0 * sin_angle * time_sec) - (0.5_f64 * gravity * time_sec * time_sec)
}

#[no_mangle]
pub extern "C" fn pack_hit_code(zone: i32, is_crit: bool) -> i32 {
    (zone << 1) | if is_crit { 1 } else { 0 }
}
