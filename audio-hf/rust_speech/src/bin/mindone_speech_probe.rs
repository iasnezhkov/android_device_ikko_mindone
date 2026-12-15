// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0
#![forbid(unsafe_code)]

use mindone_speech_param::packer::{speech_profile_index, SPEECH_PROFILE_NAMES};
use mindone_speech_param::sha256::sha256_hex;
use mindone_speech_param::{
    validate_gen95_buffer, Error, InputAttr, SpeechParser, BUFFER_SIZE, MD_VERSION_GEN95,
};
use std::fs;
use std::path::PathBuf;
use std::process::ExitCode;

const SWEEP: [(&str, u32, u32, u32, u8); 7] = [
    ("earpiece_v3", 0x01, 0x8000_0004, 3, 0),
    ("earpiece_v0", 0x01, 0x8000_0004, 0, 1),
    ("earpiece_v6", 0x01, 0x8000_0004, 6, 2),
    ("speaker_v3", 0x02, 0x8000_0004, 3, 3),
    ("wired_headset_v3", 0x04, 0x8000_0010, 3, 4),
    ("wired_headphone_v3", 0x08, 0x8000_0004, 3, 5),
    ("bt_sco_v3", 0x10, 0x8000_0008, 3, 6),
];

fn usage() -> String {
    [
        "usage: mindone_speech_probe <audio_param_dir> [options]",
        "",
        "  --sweep                 pack the seven documented routes and print their SHA-256",
        "  --md-version <hex|dec>  modem speech parameter version (default 0x3000)",
        "  --output-device <n>     Android output device bitmask (default 0x1 earpiece)",
        "  --input-device <n>      Android input device bitmask",
        "  --volume <n>            volume index (default 3)",
        "  --count <n>             parser time count written at offset 0x0c0a (default 0)",
        "  --tty-mode <n>          0 off, 2 VCO, other non-zero HCO",
        "  --feature <n>           speech feature mask: 1 LPBK, 2 BT_NREC, 0x10 HAC,",
        "                          0x20 SV, 0x40 BT_WB",
        "  --ipc-path <n>          loopback IPC path selector",
        "  --scene <name>          custom scene name",
        "  --nb-quality <n>        narrowband quality flag",
        "  --write <file>          write the packed buffer to a file",
        "  --compare <file>        compare the packed buffer against a file",
    ]
    .join("\n")
}

fn parse_number(text: &str) -> Result<u32, String> {
    let trimmed = text.trim();
    let parsed = match trimmed
        .strip_prefix("0x")
        .or_else(|| trimmed.strip_prefix("0X"))
    {
        Some(hex) => u32::from_str_radix(hex, 16),
        None => trimmed.parse::<u32>(),
    };
    parsed.map_err(|_| format!("{text} is not a number"))
}

struct Options {
    dir: PathBuf,
    sweep: bool,
    md_version: u32,
    attr: InputAttr,
    count: u8,
    scene: Option<String>,
    nb_quality: u16,
    write: Option<PathBuf>,
    compare: Option<PathBuf>,
}

fn parse_options() -> Result<Options, String> {
    let arguments: Vec<String> = std::env::args().skip(1).collect();
    let mut options = Options {
        dir: PathBuf::new(),
        sweep: false,
        md_version: MD_VERSION_GEN95,
        attr: InputAttr {
            output_device: 0x01,
            idx_volume: 3,
            ..InputAttr::default()
        },
        count: 0,
        scene: None,
        nb_quality: 0,
        write: None,
        compare: None,
    };
    let mut dir_seen = false;
    let mut index = 0usize;
    while index < arguments.len() {
        let argument = arguments[index].as_str();
        index += 1;
        let mut value = || -> Result<String, String> {
            let found = arguments
                .get(index)
                .ok_or_else(|| format!("{argument} needs a value"))?;
            index += 1;
            Ok(found.clone())
        };
        match argument {
            "--help" | "-h" => return Err(String::new()),
            "--sweep" => options.sweep = true,
            "--md-version" => options.md_version = parse_number(&value()?)?,
            "--output-device" => options.attr.output_device = parse_number(&value()?)?,
            "--input-device" => options.attr.input_device = parse_number(&value()?)?,
            "--volume" => options.attr.idx_volume = parse_number(&value()?)?,
            "--tty-mode" => options.attr.tty_mode = parse_number(&value()?)?,
            "--feature" => options.attr.speech_feature_on = parse_number(&value()?)? as u16,
            "--ipc-path" => options.attr.ipc_path = parse_number(&value()?)? as u8,
            "--count" => options.count = parse_number(&value()?)? as u8,
            "--scene" => options.scene = Some(value()?),
            "--nb-quality" => options.nb_quality = parse_number(&value()?)? as u16,
            "--write" => options.write = Some(PathBuf::from(value()?)),
            "--compare" => options.compare = Some(PathBuf::from(value()?)),
            other if other.starts_with('-') => return Err(format!("unknown option {other}")),
            other => {
                if dir_seen {
                    return Err(format!("unexpected argument {other}"));
                }
                options.dir = PathBuf::from(other);
                dir_seen = true;
            }
        }
    }
    if !dir_seen {
        return Err("an audio_param directory is required".to_string());
    }
    Ok(options)
}

fn describe(attr: &InputAttr) -> String {
    let index = speech_profile_index(attr);
    SPEECH_PROFILE_NAMES
        .get(index)
        .map_or_else(|| format!("profile{index}"), |name| (*name).to_string())
}

fn report(
    parser: &SpeechParser,
    label: &str,
    md_version: u32,
    attr: &InputAttr,
    count: u8,
) -> Result<Vec<u8>, Error> {
    let buffer = parser.build(md_version, attr, count)?;
    validate_gen95_buffer(&buffer)?;
    println!(
        "{label} size={} count={count} output={:#x} volume={} profile={} sha256={}",
        buffer.len(),
        attr.output_device,
        attr.idx_volume,
        describe(attr),
        sha256_hex(&buffer)
    );
    Ok(buffer)
}

fn run(options: &Options) -> Result<bool, String> {
    let mut parser =
        SpeechParser::load_from_dir(&options.dir).map_err(|error| format!("{error}"))?;
    parser.set_custom_scene(options.scene.as_deref());
    parser.set_nb_quality(options.nb_quality);
    let (major, minor) = parser.param_version().unwrap_or((0, 0));
    println!(
        "dir={} version={major}.{minor} volume_levels={} networks={}",
        options.dir.display(),
        parser.max_volume_levels(),
        parser.network_name(0).map_err(|error| format!("{error}"))?
    );
    if options.sweep {
        for (label, output_device, input_device, volume, count) in SWEEP {
            let attr = InputAttr {
                input_device,
                output_device,
                idx_volume: volume,
                ..options.attr
            };
            report(&parser, label, options.md_version, &attr, count)
                .map_err(|error| format!("{label}: {error}"))?;
        }
        return Ok(true);
    }
    let buffer = report(
        &parser,
        "route",
        options.md_version,
        &options.attr,
        options.count,
    )
    .map_err(|error| format!("{error}"))?;
    if let Some(path) = &options.write {
        fs::write(path, &buffer).map_err(|error| format!("{}: {error}", path.display()))?;
    }
    if let Some(path) = &options.compare {
        let golden = fs::read(path).map_err(|error| format!("{}: {error}", path.display()))?;
        if golden.len() != BUFFER_SIZE {
            return Err(format!("{} is {} bytes", path.display(), golden.len()));
        }
        match buffer
            .iter()
            .zip(golden.iter())
            .position(|(left, right)| left != right)
        {
            Some(offset) => {
                println!("MISMATCH at {offset:#06x}");
                return Ok(false);
            }
            None => println!("MATCH {}", path.display()),
        }
    }
    Ok(true)
}

fn main() -> ExitCode {
    let options = match parse_options() {
        Ok(options) => options,
        Err(message) => {
            if !message.is_empty() {
                eprintln!("mindone_speech_probe: {message}");
            }
            eprintln!("{}", usage());
            return ExitCode::from(2);
        }
    };
    match run(&options) {
        Ok(true) => ExitCode::SUCCESS,
        Ok(false) => ExitCode::FAILURE,
        Err(message) => {
            eprintln!("mindone_speech_probe: {message}");
            ExitCode::FAILURE
        }
    }
}
