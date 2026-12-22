// SPDX-License-Identifier: GPL-3.0-or-later
//! The runtime's mod folders in `<install>/mods`: list them in runtime priority order with their RomFS/ExeFS
//! contents, save `[mods] order` and `disabled` to nxrt.ini, and copy a chosen folder into place.

use crate::ini::Ini;
use crate::settings;
use serde::{Deserialize, Serialize};
use std::fs;
use std::io;
use std::path::{Path, PathBuf};

/// Xenoblade Chronicles 3 (Switch 2 Edition) title id used by the runtime's emulator-style mod layouts.
pub const XC3_TITLE_ID: &str = "010074F013262000";
const XC1_TITLE_PREFIX: &str = "0100ff500e34";

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct ModEntry {
    pub name: String,
    pub enabled: bool,
    pub pending_rebuild: bool,
    pub has_romfs: bool,
    pub has_exefs: bool,
    pub romfs_files: usize,
    pub exefs_files: usize,
    pub has_comma: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct ModsSnapshot {
    pub mods_dir: String,
    pub mods_dir_exists: bool,
    pub mods: Vec<ModEntry>,
}

pub fn mods_dir(game_dir: &Path) -> PathBuf {
    game_dir.join("mods")
}

fn check_name_chars(name: &str) -> Result<(), String> {
    if name.is_empty() {
        return Err("The mod folder name is empty.".into());
    }
    if name == "." || name == ".." || name.starts_with('.') {
        return Err(format!("'{name}' is not a valid mod folder name: it cannot start with a dot."));
    }
    if name.contains('/') || name.contains('\\') || name.contains(':') {
        return Err(format!("'{name}' is not a valid mod folder name: it contains a path separator."));
    }
    if name.chars().any(|c| c.is_control()) {
        return Err(format!("'{name}' is not a valid mod folder name: it contains a control character."));
    }
    Ok(())
}

pub fn validate_mod_name(name: &str) -> Result<(), String> {
    check_name_chars(name)?;
    if name.trim_matches(|c| c == ' ' || c == '\t') != name {
        return Err(format!("'{name}' starts or ends with a space or tab, which nxrt.ini's [mods] lists trim. Rename the folder."));
    }
    if name.contains(',') {
        return Err(format!("'{name}' contains a comma, which nxrt.ini's [mods] lists use as their separator. Rename the folder."));
    }
    Ok(())
}

fn file_kind(path: &Path) -> Option<fs::FileType> {
    fs::symlink_metadata(path).ok().map(|m| m.file_type())
}

fn real_dir(path: &Path) -> bool {
    file_kind(path).is_some_and(|t| t.is_dir())
}

fn real_file(path: &Path) -> bool {
    file_kind(path).is_some_and(|t| t.is_file())
}

fn real_dir_chain(base: &Path, parts: &[&str]) -> Option<PathBuf> {
    let mut cur = base.to_path_buf();
    if !real_dir(&cur) {
        return None;
    }
    for part in parts {
        cur = cur.join(part);
        if !real_dir(&cur) {
            return None;
        }
    }
    Some(cur)
}

fn canonicalize_best_effort(path: &Path) -> PathBuf {
    let start = if path.is_absolute() {
        path.to_path_buf()
    } else {
        std::env::current_dir().map(|d| d.join(path)).unwrap_or_else(|_| path.to_path_buf())
    };
    let mut missing: Vec<std::ffi::OsString> = Vec::new();
    let mut cur = start.as_path();
    loop {
        if let Ok(mut base) = fs::canonicalize(cur) {
            for part in missing.iter().rev() {
                base.push(part);
            }
            return base;
        }
        let Some(parent) = cur.parent() else { return start };
        let Some(name) = cur.file_name() else { return start };
        missing.push(name.to_os_string());
        cur = parent;
    }
}

fn present_mods(dir: &Path) -> Result<Vec<String>, String> {
    let rd = fs::read_dir(dir).map_err(|e| format!("cannot read {}: {e}", dir.display()))?;
    let mut out = Vec::new();
    for entry in rd {
        let entry = entry.map_err(|e| format!("cannot read {}: {e}", dir.display()))?;
        let Some(name) = entry.file_name().to_str().map(str::to_string) else { continue };
        if name.is_empty() || name.starts_with('.') {
            continue;
        }
        if real_dir(&entry.path()) {
            out.push(name);
        }
    }
    Ok(out)
}

fn config_name_list(ini: &Ini, key: &str) -> Vec<String> {
    ini.get("mods", key)
        .unwrap_or_default()
        .split(',')
        .map(|s| s.trim_matches(|c| c == ' ' || c == '\t'))
        .filter(|s| !s.is_empty())
        .map(str::to_string)
        .collect()
}

fn hex16(s: &str) -> bool {
    s.len() == 16 && s.chars().all(|c| c.is_ascii_hexdigit())
}

const CONTENT_BASES: [&[&str]; 2] = [&["atmosphere", "contents"], &["contents"]];

/// The child folder of `base` whose 16-digit hex name matches `wanted` case-insensitively.
fn title_dir(base: &Path, wanted: &str) -> Option<PathBuf> {
    if !real_dir(base) {
        return None;
    }
    let rd = fs::read_dir(base).ok()?;
    for entry in rd.flatten() {
        let Some(name) = entry.file_name().to_str().map(str::to_string) else { continue };
        if hex16(&name) && name.eq_ignore_ascii_case(wanted) && real_dir(&entry.path()) {
            return Some(entry.path());
        }
    }
    None
}

fn romfs_root(mod_dir: &Path) -> Option<PathBuf> {
    if let Some(plain) = real_dir_chain(mod_dir, &["romfs"]) {
        return Some(plain);
    }
    for parts in CONTENT_BASES {
        let Some(root) = real_dir_chain(mod_dir, parts) else { continue };
        if let Some(id_dir) = title_dir(&root, XC3_TITLE_ID) {
            if let Some(r) = real_dir_chain(&id_dir, &["romfs"]) {
                return Some(r);
            }
        }
    }
    if let Some(id_dir) = title_dir(mod_dir, XC3_TITLE_ID) {
        if let Some(r) = real_dir_chain(&id_dir, &["romfs"]) {
            return Some(r);
        }
    }
    for parts in CONTENT_BASES {
        let Some(root) = real_dir_chain(mod_dir, parts) else { continue };
        let Ok(rd) = fs::read_dir(&root) else { continue };
        let mut entries: Vec<_> = rd.flatten().collect();
        entries.sort_by_key(|e| e.file_name());
        let mut xc1_hit: Option<PathBuf> = None;
        let mut any_hits: Vec<PathBuf> = Vec::new();
        for entry in entries {
            let Some(name) = entry.file_name().to_str().map(str::to_string) else { continue };
            if !hex16(&name) {
                continue;
            }
            let Some(cand) = real_dir_chain(&entry.path(), &["romfs"]) else { continue };
            if name.to_ascii_lowercase().starts_with(XC1_TITLE_PREFIX) && xc1_hit.is_none() {
                xc1_hit = Some(cand.clone());
            }
            any_hits.push(cand);
        }
        if xc1_hit.is_some() {
            return xc1_hit;
        }
        if any_hits.len() == 1 {
            return Some(any_hits.remove(0));
        }
    }
    None
}

fn count_files(dir: &Path) -> usize {
    let Ok(rd) = fs::read_dir(dir) else { return 0 };
    let mut n = 0;
    for entry in rd.flatten() {
        let path = entry.path();
        let Some(kind) = file_kind(&path) else { continue };
        if kind.is_symlink() {
            continue;
        }
        if kind.is_dir() {
            n += count_files(&path);
        } else if kind.is_file() {
            n += 1;
        }
    }
    n
}

fn push_root(roots: &mut Vec<PathBuf>, path: PathBuf) {
    if real_dir(&path) && !roots.contains(&path) {
        roots.push(path);
    }
}

fn exefs_roots(mod_dir: &Path) -> Vec<PathBuf> {
    let mut roots = Vec::new();
    if let Some(r) = real_dir_chain(mod_dir, &["exefs"]) {
        roots.push(r);
    }
    for parts in CONTENT_BASES {
        let Some(root) = real_dir_chain(mod_dir, parts) else { continue };
        if let Some(id_dir) = title_dir(&root, XC3_TITLE_ID) {
            if let Some(r) = real_dir_chain(&id_dir, &["exefs"]) {
                push_root(&mut roots, r);
            }
        }
    }
    if let Some(id_dir) = title_dir(mod_dir, XC3_TITLE_ID) {
        if let Some(r) = real_dir_chain(&id_dir, &["exefs"]) {
            push_root(&mut roots, r);
        }
    }
    if let Some(atm) = real_dir_chain(mod_dir, &["atmosphere", "exefs_patches"]) {
        let mut subs: Vec<PathBuf> = fs::read_dir(&atm)
            .map(|rd| rd.flatten().map(|e| e.path()).filter(|p| real_dir(p)).collect())
            .unwrap_or_default();
        subs.sort();
        for sub in subs {
            push_root(&mut roots, sub);
        }
        push_root(&mut roots, atm);
    }
    roots
}

fn is_patch_file(path: &Path) -> bool {
    if !real_file(path) {
        return false;
    }
    path.extension()
        .and_then(|e| e.to_str())
        .is_some_and(|ext| ext.eq_ignore_ascii_case("pchtxt") || ext.eq_ignore_ascii_case("ips"))
}

fn count_exefs(mod_dir: &Path) -> usize {
    let mut seen: Vec<PathBuf> = Vec::new();
    let mut n = 0;
    for root in exefs_roots(mod_dir) {
        let Ok(rd) = fs::read_dir(&root) else { continue };
        for entry in rd.flatten() {
            let path = entry.path();
            if !is_patch_file(&path) {
                continue;
            }
            let key = fs::canonicalize(&path).unwrap_or_else(|_| path.clone());
            if seen.contains(&key) {
                continue;
            }
            seen.push(key);
            n += 1;
        }
    }
    n
}

pub fn list(game_dir: &Path) -> Result<ModsSnapshot, String> {
    let dir = mods_dir(game_dir);
    let mods_dir_text = crate::dump::fwd(&dir);
    if !real_dir(&dir) {
        return Ok(ModsSnapshot { mods_dir: mods_dir_text, mods_dir_exists: false, mods: Vec::new() });
    }
    let mut present = present_mods(&dir)?;
    present.sort();
    let ini_text = fs::read(game_dir.join(settings::GAME_INI)).map(|b| String::from_utf8_lossy(&b).into_owned()).unwrap_or_default();
    let ini = Ini::parse(&ini_text);
    let order = config_name_list(&ini, "order");
    let disabled = config_name_list(&ini, "disabled");
    let pending = config_name_list(&ini, "pending_rebuild");
    let mut names: Vec<String> = Vec::new();
    for name in &order {
        if present.contains(name) && !names.contains(name) {
            names.push(name.clone());
        }
    }
    for name in &present {
        if !names.contains(name) {
            names.push(name.clone());
        }
    }
    let mods = names
        .iter()
        .map(|name| {
            let mod_dir = dir.join(name);
            let rom = romfs_root(&mod_dir);
            let exe = count_exefs(&mod_dir);
            ModEntry {
                name: name.clone(),
                enabled: !disabled.contains(name),
                pending_rebuild: pending.contains(name),
                has_romfs: rom.is_some(),
                romfs_files: rom.as_deref().map(count_files).unwrap_or(0),
                has_exefs: exe > 0,
                exefs_files: exe,
                has_comma: name.contains(','),
            }
        })
        .collect();
    Ok(ModsSnapshot { mods_dir: mods_dir_text, mods_dir_exists: true, mods })
}

pub fn save_state(game_dir: &Path, order: &[String], disabled: &[String]) -> Result<ModsSnapshot, String> {
    let dir = mods_dir(game_dir);
    let present = if real_dir(&dir) { present_mods(&dir)? } else { Vec::new() };
    let mut clean_order: Vec<String> = Vec::new();
    for name in order {
        validate_mod_name(name)?;
        if present.contains(name) && !clean_order.contains(name) {
            clean_order.push(name.clone());
        }
    }
    let mut clean_disabled: Vec<String> = Vec::new();
    for name in disabled {
        validate_mod_name(name)?;
        if present.contains(name) && !clean_disabled.contains(name) {
            clean_disabled.push(name.clone());
        }
    }
    let edits = [
        settings::Edit { file: "game".into(), section: "mods".into(), key: "order".into(), value: clean_order.join(",") },
        settings::Edit { file: "game".into(), section: "mods".into(), key: "disabled".into(), value: clean_disabled.join(",") },
    ];
    settings::apply(game_dir, &edits)?;
    list(game_dir)
}

pub fn mod_folder_path(game_dir: &Path, name: &str) -> Result<PathBuf, String> {
    check_name_chars(name)?;
    let base = mods_dir(game_dir);
    let path = base.join(name);
    let meta = fs::symlink_metadata(&path).map_err(|_| format!("The mod folder '{name}' does not exist."))?;
    if !meta.file_type().is_dir() {
        return Err(format!("'{name}' is not a mod folder."));
    }
    let base_can = fs::canonicalize(&base).map_err(|e| format!("cannot resolve {}: {e}", base.display()))?;
    let path_can = fs::canonicalize(&path).map_err(|e| format!("cannot resolve {}: {e}", path.display()))?;
    if !path_can.starts_with(&base_can) {
        return Err(format!("'{name}' is not inside {}.", base.display()));
    }
    Ok(path)
}

pub fn install_folder(game_dir: &Path, source: &Path) -> Result<ModsSnapshot, String> {
    let meta = fs::symlink_metadata(source).map_err(|_| format!("{} does not exist.", source.display()))?;
    if meta.file_type().is_symlink() {
        return Err(format!("{} is a symbolic link. Choose the mod folder itself.", source.display()));
    }
    if !meta.file_type().is_dir() {
        return Err(format!("{} is not a folder.", source.display()));
    }
    let name = source
        .file_name()
        .and_then(|n| n.to_str())
        .ok_or_else(|| format!("{} has no usable folder name.", source.display()))?
        .to_string();
    validate_mod_name(&name)?;
    let base = mods_dir(game_dir);
    let src_can = fs::canonicalize(source).map_err(|e| format!("cannot resolve {}: {e}", source.display()))?;
    let base_can = canonicalize_best_effort(&base);
    if src_can.starts_with(&base_can) || base_can.starts_with(&src_can) {
        return Err(format!("Cannot add {}: it is or contains the mods folder {}.", source.display(), base.display()));
    }
    let target = base.join(&name);
    if fs::symlink_metadata(&target).is_ok() {
        return Err(format!("A mod named '{name}' already exists in {}. Rename or remove it first.", base.display()));
    }
    fs::create_dir_all(&base).map_err(|e| format!("cannot create {}: {e}", base.display()))?;
    if let Err(e) = copy_tree(&src_can, &target) {
        let _ = fs::remove_dir_all(&target);
        return Err(format!("Could not copy {} into {}: {e}", source.display(), base.display()));
    }
    list(game_dir)
}

fn copy_tree(from: &Path, to: &Path) -> io::Result<()> {
    fs::create_dir_all(to)?;
    for entry in fs::read_dir(from)? {
        let entry = entry?;
        let path = entry.path();
        let meta = fs::symlink_metadata(&path)?;
        if meta.file_type().is_symlink() {
            continue;
        }
        let dst = to.join(entry.file_name());
        if meta.file_type().is_dir() {
            copy_tree(&path, &dst)?;
        } else if meta.file_type().is_file() {
            fs::copy(&path, &dst)?;
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmp(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("xc3-mods-{}-{name}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    fn write(path: &Path, text: &str) {
        if let Some(p) = path.parent() {
            fs::create_dir_all(p).unwrap();
        }
        fs::write(path, text).unwrap();
    }

    fn mod_names(snap: &ModsSnapshot) -> Vec<&str> {
        snap.mods.iter().map(|m| m.name.as_str()).collect()
    }

    #[test]
    fn missing_mods_dir_is_not_created() {
        let game = tmp("missing");
        let snap = list(&game).unwrap();
        assert!(!snap.mods_dir_exists);
        assert!(snap.mods.is_empty());
        assert!(!mods_dir(&game).exists());
        let _ = fs::remove_dir_all(&game);
    }

    #[test]
    fn ordering_disabled_pending_and_skipped_entries_follow_runtime() {
        let game = tmp("order");
        let mods = mods_dir(&game);
        for name in ["Zeta", "Alpha", "Mid", "Beta"] {
            fs::create_dir_all(mods.join(name)).unwrap();
        }
        write(&mods.join("readme.txt"), "not a mod");
        write(&mods.join(".cheats_enabled.tsv"), "");
        write(&mods.join(".mod_layers.tsv"), "");
        fs::create_dir_all(mods.join(".hidden")).unwrap();
        write(
            &game.join("nxrt.ini"),
            "[mods]\norder = Mid, Missing, Mid, Zeta\ndisabled = Mid, Alpha\npending_rebuild = Beta\n",
        );

        let snap = list(&game).unwrap();
        assert!(snap.mods_dir_exists);
        assert_eq!(mod_names(&snap), ["Mid", "Zeta", "Alpha", "Beta"]);
        let by = |n: &str| snap.mods.iter().find(|m| m.name == n).unwrap();
        assert!(!by("Mid").enabled);
        assert!(!by("Alpha").enabled);
        assert!(by("Zeta").enabled);
        assert!(by("Beta").enabled);
        assert!(by("Beta").pending_rebuild);
        assert!(!by("Mid").pending_rebuild);
        let _ = fs::remove_dir_all(&game);
    }

    #[test]
    fn romfs_layouts_fallbacks_and_file_counts() {
        let game = tmp("romfs");
        let mods = mods_dir(&game);
        write(&mods.join("Plain/romfs/a.txt"), "a");
        write(&mods.join("Plain/romfs/sub/b.txt"), "b");
        write(&mods.join("Atm/atmosphere/contents/010074f013262000/romfs/one.txt"), "1");
        write(&mods.join("Contents/contents/010074F013262000/romfs/two.txt"), "2");
        write(&mods.join("Direct/010074F013262000/romfs/three.txt"), "3");
        write(&mods.join("Xc1/atmosphere/contents/0100ff500e34b001/romfs/x.txt"), "x");
        write(&mods.join("Xc1/contents/010074F013263009/romfs/other.txt"), "o");
        write(&mods.join("Sole/contents/010074F013263001/romfs/sole.txt"), "s");
        write(&mods.join("Ambiguous/atmosphere/contents/010074F013263001/romfs/a.txt"), "a");
        write(&mods.join("Ambiguous/atmosphere/contents/010074F013263002/romfs/b.txt"), "b");
        write(&mods.join("Neither/readme.txt"), "none");

        let snap = list(&game).unwrap();
        let by = |n: &str| snap.mods.iter().find(|m| m.name == n).unwrap();
        assert!(by("Plain").has_romfs);
        assert_eq!(by("Plain").romfs_files, 2);
        for name in ["Atm", "Contents", "Direct", "Sole"] {
            assert!(by(name).has_romfs, "{name}");
            assert_eq!(by(name).romfs_files, 1, "{name}");
        }
        assert!(by("Xc1").has_romfs);
        assert_eq!(by("Xc1").romfs_files, 1, "the XC1 fallback wins over the other title id");
        assert!(!by("Ambiguous").has_romfs);
        assert_eq!(by("Ambiguous").romfs_files, 0);
        assert!(!by("Neither").has_romfs);
        assert!(!by("Neither").has_exefs);
        let _ = fs::remove_dir_all(&game);
    }

    #[test]
    fn exefs_layouts_count_patch_files() {
        let game = tmp("exefs");
        let mods = mods_dir(&game);
        let m = mods.join("Patches");
        write(&m.join("exefs/a.pchtxt"), "");
        write(&m.join("exefs/b.ips"), "");
        write(&m.join("exefs/ignore.txt"), "");
        write(&m.join("atmosphere/contents/010074F013262000/exefs/c.pchtxt"), "");
        write(&m.join("contents/010074f013262000/exefs/d.IPS"), "");
        write(&m.join("010074F013262000/exefs/e.pchtxt"), "");
        write(&m.join("atmosphere/exefs_patches/pack/f.pchtxt"), "");
        write(&m.join("atmosphere/exefs_patches/g.ips"), "");

        let snap = list(&game).unwrap();
        assert_eq!(snap.mods[0].exefs_files, 7);
        assert!(snap.mods[0].has_exefs);
        assert!(!snap.mods[0].has_romfs);
        let _ = fs::remove_dir_all(&game);
    }

    #[test]
    fn save_state_preserves_ini_and_seeds_missing_baseline() {
        let game = tmp("save");
        let mods = mods_dir(&game);
        fs::create_dir_all(mods.join("B")).unwrap();
        fs::create_dir_all(mods.join("A")).unwrap();
        let original = "# keep this\r\n[fs]\r\nromfs = game/romfs ; keep\r\n\r\n[mods]\r\norder = A, B\r\npending_rebuild = A\r\ndisabled = B\r\n\r\n[other]\r\nkey = value\r\n";
        write(&game.join("nxrt.ini"), original);

        let snap = save_state(&game, &["B".into(), "B".into(), "Missing".into(), "A".into()], &["A".into(), "A".into()]).unwrap();
        let text = fs::read_to_string(game.join("nxrt.ini")).unwrap();
        assert!(text.contains("# keep this\r\n"));
        assert!(text.contains("romfs = game/romfs ; keep\r\n"));
        assert!(text.contains("pending_rebuild = A\r\n"));
        assert!(text.contains("[other]\r\nkey = value\r\n"));
        assert!(text.contains("order = B,A\r\n"));
        assert!(text.contains("disabled = A\r\n"));
        assert_eq!(mod_names(&snap), ["B", "A"]);
        assert!(snap.mods[0].enabled);
        assert!(!snap.mods[1].enabled);
        assert!(!game.join("controls.ini").exists());

        let fresh = tmp("save-missing");
        fs::create_dir_all(mods_dir(&fresh).join("M")).unwrap();
        save_state(&fresh, &["M".into()], &[]).unwrap();
        let ini = Ini::parse(&fs::read_to_string(fresh.join("nxrt.ini")).unwrap());
        assert_eq!(ini.get("mods", "order").as_deref(), Some("M"));
        assert_eq!(ini.get("am", "operation_mode").as_deref(), Some("docked"));
        assert!(!fresh.join("controls.ini").exists());
        let _ = fs::remove_dir_all(&game);
        let _ = fs::remove_dir_all(&fresh);
    }

    #[test]
    fn validation_and_mod_folder_path_rules() {
        for bad in ["", ".", "..", ".hidden", "a/b", "a\\b", "a:b", "a,b", "a\0b", " lead", "trail ", "\ttab", "tab\t"] {
            assert!(validate_mod_name(bad).is_err(), "{bad:?}");
            if bad != "a,b" {
                assert!(mod_folder_path(Path::new("."), bad).is_err(), "{bad:?}");
            }
        }
        assert!(validate_mod_name("My Mod").is_ok());

        let game = tmp("paths");
        let mods = mods_dir(&game);
        fs::create_dir_all(mods.join("Comma,Name")).unwrap();
        fs::create_dir_all(mods.join(" Normal ")).unwrap();
        fs::create_dir_all(mods.join("Normal")).unwrap();
        write(&mods.join("file.txt"), "x");
        assert_eq!(mod_folder_path(&game, "Comma,Name").unwrap(), mods.join("Comma,Name"));
        assert_eq!(mod_folder_path(&game, " Normal ").unwrap(), mods.join(" Normal "));
        assert!(mod_folder_path(&game, "Normal").is_ok());
        assert!(mod_folder_path(&game, "missing").is_err());
        assert!(mod_folder_path(&game, "file.txt").is_err());
        assert!(save_state(&game, &["Comma,Name".into()], &[]).is_err());
        assert!(save_state(&game, &[" Normal ".into()], &[]).is_err());
        assert!(save_state(&game, &["../escape".into()], &[]).is_err());
        let _ = fs::remove_dir_all(&game);
    }

    #[test]
    fn install_folder_copies_and_rejects_unsafe_sources() {
        let root = tmp("install");
        let game = root.join("game");
        fs::create_dir_all(&game).unwrap();
        let source = root.join("MyMod");
        write(&source.join("romfs/a.txt"), "a");
        write(&source.join("exefs/b.pchtxt"), "b");

        let snap = install_folder(&game, &source).unwrap();
        assert_eq!(mod_names(&snap), ["MyMod"]);
        assert_eq!(fs::read_to_string(mods_dir(&game).join("MyMod/romfs/a.txt")).unwrap(), "a");
        assert_eq!(fs::read_to_string(mods_dir(&game).join("MyMod/exefs/b.pchtxt")).unwrap(), "b");
        assert!(fs::read_to_string(source.join("romfs/a.txt")).is_ok());
        assert_eq!(snap.mods[0].romfs_files, 1);
        assert_eq!(snap.mods[0].exefs_files, 1);

        assert!(install_folder(&game, &source).is_err(), "duplicate name");
        assert!(install_folder(&game, &mods_dir(&game)).is_err(), "the mods folder itself");
        assert!(install_folder(&game, &root).is_err(), "an ancestor of the mods folder");
        assert!(install_folder(&game, &mods_dir(&game).join("MyMod")).is_err(), "inside the mods folder");

        let comma = root.join("Bad,Name");
        fs::create_dir_all(&comma).unwrap();
        assert!(install_folder(&game, &comma).is_err(), "comma names cannot be saved");
        assert!(!mods_dir(&game).join("Bad,Name").exists());
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn install_rejects_an_ancestor_when_game_dir_does_not_exist() {
        let root = tmp("install-missing");
        let source = root.join("Parent");
        fs::create_dir_all(&source).unwrap();
        let game = source.join("not-created").join("game");
        assert!(install_folder(&game, &source).is_err(), "ancestor of a missing game dir");
        assert!(!game.exists());
        let _ = fs::remove_dir_all(&root);
    }
}
