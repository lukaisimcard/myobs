//! Tiny C ABI over the ntsc-rs effect core (crates/ntscrs), used by the myobs-ntsc OBS plugin.
//!
//! Settings are exposed generically through the ntsc-rs setting descriptors (the same list the ntsc-rs GUI and
//! OpenFX/After Effects plugins build their UIs from), so every ntsc-rs setting is reachable from C without
//! duplicating the list here. Descriptors are flattened depth-first; groups have kind GROUP and their children point
//! back at them through `parent`.

use std::{
    ffi::{c_char, CStr, CString},
    panic::{catch_unwind, AssertUnwindSafe},
    ptr,
    sync::OnceLock,
};

use ntsc_rs::{
    settings::{EnumValue, SettingDescriptor, SettingID, SettingKind, Settings, SettingsList},
    yiq_fielding::{BlitInfo, DeinterlaceMode, Rgbx, YiqView},
    NtscEffect,
};

pub const KIND_ENUM: i32 = 0;
pub const KIND_PERCENT: i32 = 1;
pub const KIND_INT: i32 = 2;
pub const KIND_FLOAT: i32 = 3;
pub const KIND_BOOL: i32 = 4;
pub const KIND_GROUP: i32 = 5;

struct FlatOption {
    label: CString,
    description: Option<CString>,
    value: u32,
}

struct FlatDesc {
    name: CString,
    label: CString,
    description: Option<CString>,
    kind: i32,
    parent: i32,
    logarithmic: bool,
    min: f64,
    max: f64,
    options: Vec<FlatOption>,
    id: SettingID<NtscEffect>,
}

struct Registry {
    list: SettingsList<NtscEffect>,
    descs: Vec<FlatDesc>,
}

fn cstr(s: &str) -> CString {
    CString::new(s.replace('\0', "")).unwrap()
}

fn flatten(out: &mut Vec<FlatDesc>, descs: &[SettingDescriptor<NtscEffect>], parent: i32) {
    for d in descs {
        let (kind, log, min, max, options) = match &d.kind {
            SettingKind::Enumeration { options } => (
                KIND_ENUM,
                false,
                0.0,
                0.0,
                options
                    .iter()
                    .map(|o| FlatOption {
                        label: cstr(o.label),
                        description: o.description.map(cstr),
                        value: o.index,
                    })
                    .collect(),
            ),
            SettingKind::Percentage { logarithmic } => (KIND_PERCENT, *logarithmic, 0.0, 1.0, vec![]),
            SettingKind::IntRange { range } => {
                (KIND_INT, false, *range.start() as f64, *range.end() as f64, vec![])
            }
            SettingKind::FloatRange { range, logarithmic } => {
                (KIND_FLOAT, *logarithmic, *range.start() as f64, *range.end() as f64, vec![])
            }
            SettingKind::Boolean => (KIND_BOOL, false, 0.0, 1.0, vec![]),
            SettingKind::Group { .. } => (KIND_GROUP, false, 0.0, 1.0, vec![]),
        };
        let index = out.len() as i32;
        out.push(FlatDesc {
            name: cstr(d.id.name),
            label: cstr(d.label),
            description: d.description.map(cstr),
            kind,
            parent,
            logarithmic: log,
            min,
            max,
            options,
            id: d.id.clone(),
        });
        if let SettingKind::Group { children } = &d.kind {
            flatten(out, children, index);
        }
    }
}

fn registry() -> &'static Registry {
    static REG: OnceLock<Registry> = OnceLock::new();
    REG.get_or_init(|| {
        let list = SettingsList::<NtscEffect>::new();
        let mut descs = Vec::new();
        flatten(&mut descs, &list.setting_descriptors, -1);
        Registry { list, descs }
    })
}

fn opt_ptr(s: &Option<CString>) -> *const c_char {
    s.as_ref().map_or(ptr::null(), |s| s.as_ptr())
}

#[repr(C)]
pub struct NtscDesc {
    pub name: *const c_char,
    pub label: *const c_char,
    pub description: *const c_char,
    pub kind: i32,
    pub parent: i32,
    pub logarithmic: i32,
    pub min: f64,
    pub max: f64,
    pub num_options: u32,
}

/// Opaque settings handle (wraps ntsc_rs::NtscEffect).
pub struct NtscSettings(NtscEffect);

/// Opaque processor handle: owns the reusable YIQ buffer.
pub struct NtscProcessor {
    buf: Vec<f32>,
}

#[no_mangle]
pub extern "C" fn ntsc_version() -> *const c_char {
    c"ntsc-rs 0.9.7 (8cfc510)".as_ptr()
}

#[no_mangle]
pub extern "C" fn ntsc_desc_count() -> u32 {
    registry().descs.len() as u32
}

/// # Safety
/// `out` must be valid. Returned strings live for the process lifetime.
#[no_mangle]
pub unsafe extern "C" fn ntsc_desc_get(index: u32, out: *mut NtscDesc) -> bool {
    let Some(d) = registry().descs.get(index as usize) else { return false };
    if out.is_null() {
        return false;
    }
    *out = NtscDesc {
        name: d.name.as_ptr(),
        label: d.label.as_ptr(),
        description: opt_ptr(&d.description),
        kind: d.kind,
        parent: d.parent,
        logarithmic: d.logarithmic as i32,
        min: d.min,
        max: d.max,
        num_options: d.options.len() as u32,
    };
    true
}

/// # Safety
/// Out pointers may be null. Returned strings live for the process lifetime.
#[no_mangle]
pub unsafe extern "C" fn ntsc_desc_option(
    index: u32,
    option: u32,
    label: *mut *const c_char,
    description: *mut *const c_char,
    value: *mut u32,
) -> bool {
    let Some(d) = registry().descs.get(index as usize) else { return false };
    let Some(o) = d.options.get(option as usize) else { return false };
    if !label.is_null() {
        *label = o.label.as_ptr();
    }
    if !description.is_null() {
        *description = opt_ptr(&o.description);
    }
    if !value.is_null() {
        *value = o.value;
    }
    true
}

#[no_mangle]
pub extern "C" fn ntsc_settings_new() -> *mut NtscSettings {
    Box::into_raw(Box::new(NtscSettings(NtscEffect::default())))
}

/// # Safety
/// `s` must come from this library or be null.
#[no_mangle]
pub unsafe extern "C" fn ntsc_settings_clone(s: *const NtscSettings) -> *mut NtscSettings {
    if s.is_null() {
        return ptr::null_mut();
    }
    Box::into_raw(Box::new(NtscSettings((*s).0.clone())))
}

/// # Safety
/// `s` must come from this library or be null.
#[no_mangle]
pub unsafe extern "C" fn ntsc_settings_free(s: *mut NtscSettings) {
    if !s.is_null() {
        drop(Box::from_raw(s));
    }
}

/// Value of a setting as a double: enums are their index value, bools/groups 0 or 1.
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn ntsc_settings_get(s: *const NtscSettings, index: u32) -> f64 {
    let Some(d) = registry().descs.get(index as usize) else { return 0.0 };
    if s.is_null() {
        return 0.0;
    }
    let e = &(*s).0;
    match d.kind {
        KIND_ENUM => e.get_field::<EnumValue>(&d.id).map(|v| v.0 as f64),
        KIND_PERCENT | KIND_FLOAT => e.get_field::<f32>(&d.id).map(|v| v as f64),
        KIND_INT => e.get_field::<i32>(&d.id).map(|v| v as f64),
        _ => e.get_field::<bool>(&d.id).map(|v| if v { 1.0 } else { 0.0 }),
    }
    .unwrap_or(0.0)
}

/// Set a setting from a double (clamped to its range). Returns false on bad index/enum value.
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn ntsc_settings_set(s: *mut NtscSettings, index: u32, value: f64) -> bool {
    let Some(d) = registry().descs.get(index as usize) else { return false };
    if s.is_null() || !value.is_finite() {
        return false;
    }
    let e = &mut (*s).0;
    match d.kind {
        KIND_ENUM => {
            let v = value as u32;
            if !d.options.iter().any(|o| o.value == v) {
                return false;
            }
            e.set_field::<EnumValue>(&d.id, EnumValue(v)).is_ok()
        }
        KIND_PERCENT | KIND_FLOAT => e
            .set_field::<f32>(&d.id, value.clamp(d.min, d.max) as f32)
            .is_ok(),
        KIND_INT => e
            .set_field::<i32>(&d.id, value.round().clamp(d.min, d.max) as i32)
            .is_ok(),
        _ => e.set_field::<bool>(&d.id, value != 0.0).is_ok(),
    }
}

/// Parse an ntsc-rs preset (JSON, also accepts ntscQT presets). Returns null on error and, if `err` is non-null, a
/// message that must be freed with ntsc_string_free.
/// # Safety
/// `json` must be a valid NUL-terminated string.
#[no_mangle]
pub unsafe extern "C" fn ntsc_settings_from_json(json: *const c_char, err: *mut *mut c_char) -> *mut NtscSettings {
    if !err.is_null() {
        *err = ptr::null_mut();
    }
    if json.is_null() {
        return ptr::null_mut();
    }
    let text = String::from_utf8_lossy(CStr::from_ptr(json).to_bytes()).into_owned();
    let text = text.trim_start_matches('\u{feff}');
    match registry().list.from_json(text) {
        Ok(e) => Box::into_raw(Box::new(NtscSettings(e))),
        Err(e) => {
            if !err.is_null() {
                *err = cstr(&e.to_string()).into_raw();
            }
            ptr::null_mut()
        }
    }
}

/// Serialize to ntsc-rs preset JSON (loadable by the ntsc-rs app). Free with ntsc_string_free.
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn ntsc_settings_to_json(s: *const NtscSettings) -> *mut c_char {
    if s.is_null() {
        return ptr::null_mut();
    }
    match registry().list.to_json_string(&(*s).0) {
        Ok(j) => cstr(&j).into_raw(),
        Err(_) => ptr::null_mut(),
    }
}

/// # Safety
/// `s` must come from this library or be null.
#[no_mangle]
pub unsafe extern "C" fn ntsc_string_free(s: *mut c_char) {
    if !s.is_null() {
        drop(CString::from_raw(s));
    }
}

#[no_mangle]
pub extern "C" fn ntsc_processor_new() -> *mut NtscProcessor {
    // Build the global context (thread pool) up front so the first frame is not slow.
    let _ = ntsc_rs::ctx::global();
    Box::into_raw(Box::new(NtscProcessor { buf: Vec::new() }))
}

/// # Safety
/// `p` must come from this library or be null.
#[no_mangle]
pub unsafe extern "C" fn ntsc_processor_free(p: *mut NtscProcessor) {
    if !p.is_null() {
        drop(Box::from_raw(p));
    }
}

/// Apply the effect to an 8-bit RGBA frame (alpha ignored, output alpha is opaque). `src` and `dst` may not overlap.
/// Runs on the ntsc-rs thread pool and blocks until done. Returns false on bad arguments or an internal panic.
/// # Safety
/// `src` must hold `src_stride * height` bytes and `dst` `dst_stride * height` bytes.
#[no_mangle]
pub unsafe extern "C" fn ntsc_process_rgba(
    p: *mut NtscProcessor,
    s: *const NtscSettings,
    src: *const u8,
    src_stride: u32,
    dst: *mut u8,
    dst_stride: u32,
    width: u32,
    height: u32,
    frame_num: u64,
) -> bool {
    if p.is_null() || s.is_null() || src.is_null() || dst.is_null() || width < 2 || height < 2 {
        return false;
    }
    let (w, h) = (width as usize, height as usize);
    if (src_stride as usize) < w * 4 || (dst_stride as usize) < w * 4 {
        return false;
    }
    let proc_ = &mut *p;
    let effect = &(*s).0;
    let src = std::slice::from_raw_parts(src, src_stride as usize * h);
    let dst = std::slice::from_raw_parts_mut(dst, dst_stride as usize * h);
    let frame = frame_num as usize;
    catch_unwind(AssertUnwindSafe(|| {
        let ctx = ntsc_rs::ctx::global();
        let field = effect.use_field.to_yiq_field(frame);
        let len = YiqView::buf_length_for((w, h), field);
        proc_.buf.resize(len, 0.0);
        let mut view = YiqView::from_parts(&mut proc_.buf[..len], (w, h), field);
        view.set_from_strided_buffer::<Rgbx, u8, _>(
            ctx,
            src,
            BlitInfo::from_full_frame(w, h, src_stride as usize),
            (),
        );
        effect.apply_effect_to_yiq(ctx, &mut view, frame, [1.0, 1.0]);
        view.write_to_strided_buffer::<Rgbx, u8, _>(
            ctx,
            dst,
            BlitInfo::from_full_frame(w, h, dst_stride as usize),
            DeinterlaceMode::Bob,
            (),
        );
    }))
    .is_ok()
}
