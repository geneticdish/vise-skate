// Modified for vise-skate: configurable ride physics and animation timing.
use std::sync::atomic::{AtomicU32,Ordering};
static GRIND:AtomicU32=AtomicU32::new(0);
pub fn set_grind(level:u32)->bool {
    if level>4 {return false;}
    GRIND.store(level,Ordering::Relaxed);
    true
}
pub fn grind_distance(native:f32)->f32 {
    native * [1.0,1.25,1.5,2.0,3.0][GRIND.load(Ordering::Relaxed) as usize]
}
#[test]
fn grind_range(){
    for (i,want) in [0.25,0.3125,0.375,0.5,0.75].into_iter().enumerate(){
        assert!(set_grind(i as u32));
        assert_eq!(grind_distance(0.25),want);
    }
    assert!(!set_grind(5));
    assert!(set_grind(0));
}
static VALUES:AtomicU32=AtomicU32::new(10 | (10<<8));
pub fn set(g:u32,f:u32)->bool {
    if !(1..=20).contains(&g) || !(5..=30).contains(&f) {return false;}
    VALUES.store(g|(f<<8),Ordering::Relaxed);
    true
}
pub fn gravity()->f32 { (VALUES.load(Ordering::Relaxed)&255) as f32 / 10.0 }
pub fn clip_rate(path:&[String])->f32 {
    for key in path {
        if key.contains("KICKFLIP") || key.contains("HEELFLIP") {
            if key.ends_with("_G") || key.contains("_OUT") || key.contains("BODYSPIN") {return 1.0;}
            return (VALUES.load(Ordering::Relaxed)>>8) as f32 / 10.0;
        }
    }
    1.0
}
#[test]
fn rates(){
    assert!(set(5,20));
    assert!(!set(0,10)); assert!(!set(10,31));
    assert_eq!(gravity(),0.5);
    for name in ["B_KICKFLIP_IN_A","B_HEELFLIP_CYC1","B_N_KICKFLIP_CYC2"]{
        assert_eq!(clip_rate(&[name.into(),"child".into()]),2.0);
    }
    for name in ["B_KICKFLIP_IN_G","B_HEELFLIP_OUT","IA_BODYSPIN_OLLIE_BS_0_N","OLLIE","BACKFLIP"]{
        assert_eq!(clip_rate(&[name.into()]),1.0);
    }
    assert!(set(10,10)); assert_eq!(gravity(),1.0);
}
