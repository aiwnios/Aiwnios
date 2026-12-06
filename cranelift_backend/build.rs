// Build script for the Cranelift bridge.
//
// Two jobs:
//  1. Generate Rust constants from the C headers, so the backend never keeps a
//     second hand-maintained copy of the IC_*/RT_*/ICF_*/CLSF_* values.
//  2. Optionally regenerate `c/cl_bridge_generated.h` with cbindgen when
//     `AIWN_UPDATE_CL_BRIDGE=1` is set. Normal builds never mutate the C source
//     tree.
use std::env;
use std::fs;
use std::path::Path;

fn main() {
    let crate_dir = env::var("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR");
    let crate_dir = Path::new(&crate_dir);
    let c_dir = crate_dir.join("..").join("c");

    // Both headers are inputs to the generated Rust constants.
    for f in ["aiwn_lexparser.h", "aiwn_hash.h"] {
        println!("cargo:rerun-if-changed={}", c_dir.join(f).display());
    }
    println!("cargo:rerun-if-env-changed=AIWN_UPDATE_CL_BRIDGE");

    generate_constants(&c_dir);

    if env::var_os("AIWN_UPDATE_CL_BRIDGE").is_some() {
        println!("cargo:rerun-if-changed=cbindgen.toml");
        println!("cargo:rerun-if-changed=src/lib.rs");
        println!("cargo:rerun-if-changed=src/hash.rs");
        let out = c_dir.join("cl_bridge_generated.h");
        match cbindgen::generate(crate_dir) {
            Ok(bindings) => {
                bindings.write_to_file(&out);
            }
            Err(e) => panic!("cbindgen failed to generate {}: {}", out.display(), e),
        }
    }
}

// Strip C comments so enum/define parsing sees only code.  Handles // to EOL
// and nested-ish /* ... */ blocks (C doesn't nest them).
fn strip_comments(src: &str) -> String {
    let mut out = String::with_capacity(src.len());
    let bytes = src.as_bytes();
    let mut i = 0;
    let mut line_comment = false;
    let mut block_comment = false;
    while i < bytes.len() {
        let c = bytes[i] as char;
        if line_comment {
            if c == '\n' {
                line_comment = false;
                out.push(c);
            }
            i += 1;
            continue;
        }
        if block_comment {
            if c == '*' && i + 1 < bytes.len() && bytes[i + 1] == b'/' {
                block_comment = false;
                i += 2;
            } else {
                if c == '\n' {
                    out.push(c);
                }
                i += 1;
            }
            continue;
        }
        if c == '/' && i + 1 < bytes.len() {
            if bytes[i + 1] == b'/' {
                line_comment = true;
                i += 2;
                continue;
            }
            if bytes[i + 1] == b'*' {
                block_comment = true;
                i += 2;
                continue;
            }
        }
        out.push(c);
        i += 1;
    }
    out
}

fn parse_int(s: &str) -> Option<i64> {
    let s = s.trim().trim_end_matches('u').trim_end_matches('U');
    if let Some(hex) = s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
        i64::from_str_radix(hex, 16).ok()
    } else {
        s.parse::<i64>().ok()
    }
}

// Parse every entry of an anonymous C enum starting at `start` and ending at
// the first `}`.  Entries without `=` use the previous value + 1 (C semantics).
fn parse_enum(src: &str, start: &str) -> Vec<(String, i64)> {
    let Some(pos) = src.find(start) else {
        panic!("build.rs: enum entry {start} not found in C header");
    };
    let end = src[pos..]
        .find('}')
        .unwrap_or_else(|| panic!("build.rs: unterminated enum containing {start}"));
    let body = &src[pos..pos + end];
    let mut out = Vec::new();
    let mut next = 0i64;
    for entry in body.split(',') {
        let entry = entry.trim();
        if entry.is_empty() {
            continue;
        }
        let (name, value) = match entry.split_once('=') {
            Some((name, value)) => {
                let v = parse_int(value).unwrap_or_else(|| {
                    panic!("build.rs: cannot parse enum value {value:?} for {name:?}")
                });
                (name.trim(), v)
            }
            None => (entry, next),
        };
        next = value + 1;
        // HolyC/C use e.g. RT_I8i while Rust names use RT_I8I.  Uppercase so
        // the generated Rust identifiers match the ones used in the backend.
        out.push((name.to_uppercase(), value));
    }
    out
}

fn parse_defines(src: &str, prefix: &str) -> Vec<(String, i64)> {
    let mut out = Vec::new();
    for line in src.lines() {
        let line = line.trim();
        let Some(rest) = line.strip_prefix("#define") else { continue };
        let mut it = rest.split_whitespace();
        let Some(name) = it.next() else { continue };
        if !name.starts_with(prefix) {
            continue;
        }
        // Some CMT_* defines are marker macros with no numeric value; skip
        // those.  Required numeric constants are checked below.
        let Some(value) = it.next().and_then(parse_int) else {
            continue;
        };
        out.push((name.to_uppercase(), value));
    }
    out
}

fn generate_constants(c_dir: &Path) {
    let lex = strip_comments(
        &fs::read_to_string(c_dir.join("aiwn_lexparser.h"))
            .expect("build.rs: cannot read c/aiwn_lexparser.h"),
    );
    let hash = strip_comments(
        &fs::read_to_string(c_dir.join("aiwn_hash.h"))
            .expect("build.rs: cannot read c/aiwn_hash.h"),
    );

    let mut consts = parse_enum(&lex, "IC_GOTO");
    consts.extend(parse_enum(&lex, "ICF_SPILLED"));
    consts.extend(parse_defines(&lex, "CMT_"));
    consts.extend(parse_defines(&hash, "RT_"));
    consts.extend(parse_defines(&hash, "CLSF_"));
    // HTT_BITS is the mask of all HTT_* type bits in CHash::type (HTF_*
    // flags share the word but are deliberately excluded).  Derive it from
    // the C defines instead of hardcoding 0x39f in hash.rs.
    let htt_bits: u32 = parse_defines(&hash, "HTT_")
        .iter()
        .fold(0u32, |acc, (_, v)| acc | (*v as u32));

    // Sanity checks: a missing/renamed constant must fail the build loudly
    // rather than silently changing the backend's behaviour.
    let names: Vec<&str> = consts.iter().map(|(n, _)| n.as_str()).collect();
    for required in [
        "IC_GOTO", "IC_LOCK", "IC_CNT", "ICF_LOCK_EXPR", "CMT_LABEL",
        "CMT_RELOC_U64", "RT_F64", "CLSF_CIMPORT",
    ] {
        assert!(
            names.contains(&required),
            "build.rs: C header no longer defines {required}"
        );
    }
    assert!(htt_bits != 0, "build.rs: no HTT_* defines found in aiwn_hash.h");

    let mut text = String::from("// Generated by build.rs from c/aiwn_lexparser.h and c/aiwn_hash.h.\n");
    for (name, value) in consts {
        text.push_str(&format!("pub(crate) const {name}: i32 = {value};\n"));
    }
    text.push_str(&format!("pub(crate) const HTT_BITS: u32 = {htt_bits:#x};\n"));
    let out_dir = env::var("OUT_DIR").expect("OUT_DIR");
    let path = Path::new(&out_dir).join("ir_constants.rs");
    fs::write(&path, text).unwrap_or_else(|e| panic!("build.rs: cannot write {}: {e}", path.display()));
}
