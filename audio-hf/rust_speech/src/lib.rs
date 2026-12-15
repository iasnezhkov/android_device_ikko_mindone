// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0
#![forbid(unsafe_code)]

pub mod packer;
pub mod sha256;
pub mod xml;

use std::collections::BTreeMap;
use std::fmt;
use std::fs::File;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

pub use packer::{
    md_param_data_header, speech_profile_index, validate_gen95_buffer, InputAttr, BUFFER_SIZE,
    MD_VERSION_GEN95, NETWORK_BITS, SPEECH_PROFILE_NAMES,
};

pub const AUDIO_TYPES: [&str; 5] = [
    "Speech",
    "SpeechDMNR",
    "SpeechGeneral",
    "SpeechMagiClarity",
    "SpeechNetwork",
];

pub const OPTION_FILES: [&str; 3] = [
    "AudioParamOptions.xml",
    "AudioParamOptions_mgvi.xml",
    "AudioParamOptions_vext.xml",
];

pub const PARAM_VERSION_OPTION: &str = "SPH_PARAM_VERSION";
pub const DEFAULT_SCENE: &str = "Default";
pub const MAX_XML_BYTES: u64 = 16 * 1024 * 1024;

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    Io(String),
    MissingFile(String),
    Xml(String),
    Version {
        requested: (u32, u32),
        declared: (u32, u32),
    },
    Param(String),
    Lookup(String),
    Capacity {
        need: usize,
        have: usize,
    },
    Layout(String),
    NullArgument,
}

impl Error {
    pub fn code(&self) -> i32 {
        match self {
            Error::NullArgument => -1,
            Error::Io(_) => -2,
            Error::MissingFile(_) => -3,
            Error::Xml(_) => -4,
            Error::Version { .. } => -5,
            Error::Param(_) => -6,
            Error::Lookup(_) => -7,
            Error::Capacity { .. } => -8,
            Error::Layout(_) => -9,
        }
    }
}

impl fmt::Display for Error {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Io(detail) => write!(formatter, "input/output failure: {detail}"),
            Error::MissingFile(name) => write!(formatter, "missing {name}"),
            Error::Xml(detail) => write!(formatter, "malformed XML: {detail}"),
            Error::Version {
                requested,
                declared,
            } => write!(
                formatter,
                "modem reports version {}.{} while the parameters declare {}.{}",
                requested.0, requested.1, declared.0, declared.1
            ),
            Error::Param(detail) => write!(formatter, "parameter failure: {detail}"),
            Error::Lookup(detail) => write!(formatter, "no ParamTree match for {detail}"),
            Error::Capacity { need, have } => {
                write!(formatter, "need {need} bytes, got {have}")
            }
            Error::Layout(detail) => write!(formatter, "layout failure: {detail}"),
            Error::NullArgument => write!(formatter, "null argument"),
        }
    }
}

impl std::error::Error for Error {}

#[derive(Clone, Debug, Default)]
pub struct SpeechSources {
    files: BTreeMap<String, String>,
}

impl SpeechSources {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn insert(&mut self, name: &str, xml: &str) -> &mut Self {
        self.files.insert(name.to_string(), xml.to_string());
        self
    }

    pub fn get(&self, name: &str) -> Option<&str> {
        self.files.get(name).map(String::as_str)
    }

    pub fn from_dir(dir: &Path) -> Result<Self, Error> {
        let mut sources = Self::default();
        for name in OPTION_FILES {
            let path = dir.join(name);
            if !path.is_file() {
                continue;
            }
            sources.insert(name, &read_to_string(&path)?);
        }
        for audio_type in AUDIO_TYPES {
            for suffix in ["_ParamUnitDesc.xml", "_AudioParam.xml"] {
                let name = format!("{audio_type}{suffix}");
                let path = dir.join(&name);
                if !path.is_file() {
                    return Err(Error::MissingFile(path.display().to_string()));
                }
                sources.insert(&name, &read_to_string(&path)?);
            }
        }
        Ok(sources)
    }
}

fn read_to_string(path: &Path) -> Result<String, Error> {
    let file =
        File::open(path).map_err(|error| Error::Io(format!("{}: {error}", path.display())))?;
    let mut text = String::new();
    file.take(MAX_XML_BYTES + 1)
        .read_to_string(&mut text)
        .map_err(|error| Error::Io(format!("{}: {error}", path.display())))?;
    if text.len() as u64 > MAX_XML_BYTES {
        return Err(Error::Io(format!(
            "{} is larger than {MAX_XML_BYTES} bytes",
            path.display()
        )));
    }
    Ok(text)
}

#[derive(Clone, Debug)]
pub struct SpeechParser {
    options: BTreeMap<String, String>,
    descs: BTreeMap<String, xml::ParamUnitDesc>,
    params: BTreeMap<String, xml::AudioParam>,
    max_volume_levels: u32,
    network_names: Vec<String>,
    custom_scene: Option<String>,
    nb_quality: u16,
}

impl SpeechParser {
    pub fn load(sources: &SpeechSources) -> Result<Self, Error> {
        let mut options = BTreeMap::new();
        for name in OPTION_FILES {
            if let Some(text) = sources.get(name) {
                xml::parse_options(text, &mut options)?;
            }
        }
        let mut descs = BTreeMap::new();
        let mut params = BTreeMap::new();
        for audio_type in AUDIO_TYPES {
            let desc_name = format!("{audio_type}_ParamUnitDesc.xml");
            let param_name = format!("{audio_type}_AudioParam.xml");
            let desc_text = sources
                .get(&desc_name)
                .ok_or_else(|| Error::MissingFile(desc_name.clone()))?;
            let param_text = sources
                .get(&param_name)
                .ok_or_else(|| Error::MissingFile(param_name.clone()))?;
            descs.insert(
                audio_type.to_string(),
                xml::parse_param_unit_desc(desc_text, &options)?,
            );
            params.insert(audio_type.to_string(), xml::parse_audio_param(param_text)?);
        }
        let max_volume_levels = descs
            .get("Speech")
            .and_then(|desc| desc.category_type("VolIndex"))
            .map(|entry| entry.first_group_len as u32)
            .unwrap_or(0);
        let mut parser = SpeechParser {
            options,
            descs,
            params,
            max_volume_levels,
            network_names: Vec::new(),
            custom_scene: None,
            nb_quality: 0,
        };
        parser.network_names = parser.resolve_network_names()?;
        Ok(parser)
    }

    pub fn load_from_dir(dir: &Path) -> Result<Self, Error> {
        Self::load(&SpeechSources::from_dir(dir)?)
    }

    pub fn option(&self, name: &str) -> Option<&str> {
        self.options.get(name).map(String::as_str)
    }

    pub fn max_volume_levels(&self) -> u32 {
        self.max_volume_levels
    }

    pub fn nb_quality(&self) -> u16 {
        self.nb_quality
    }

    pub fn set_nb_quality(&mut self, value: u16) {
        self.nb_quality = value;
    }

    pub fn set_custom_scene(&mut self, scene: Option<&str>) {
        self.custom_scene = scene.map(str::to_string);
    }

    pub fn param_version(&self) -> Option<(u32, u32)> {
        let text = self.option(PARAM_VERSION_OPTION)?;
        let mut fields = text.trim().split('.');
        let first = fields.next()?.trim().parse::<u8>().ok()?;
        let second = match fields.next() {
            Some(field) => field.trim().parse::<u8>().ok()?,
            None => 0,
        };
        if first == 0 && second == 0 {
            return None;
        }
        Some((u32::from(first), u32::from(second)))
    }

    pub fn check_md_version(&self, md_version: u32) -> Result<(), Error> {
        let requested = (md_version >> 12, (md_version >> 8) & 0xF);
        match self.param_version() {
            Some(declared) if declared == requested => Ok(()),
            Some(declared) => Err(Error::Version {
                requested,
                declared,
            }),
            None => Err(Error::Version {
                requested,
                declared: (0, 0),
            }),
        }
    }

    pub fn categories(&self, audio_type: &str, category_type: &str) -> Result<Vec<String>, Error> {
        let desc = self
            .descs
            .get(audio_type)
            .ok_or_else(|| Error::Param(format!("{audio_type} is not loaded")))?;
        let entry = desc.category_type(category_type).ok_or_else(|| {
            Error::Param(format!("{audio_type} has no {category_type} CategoryType"))
        })?;
        Ok(entry.categories.clone())
    }

    pub fn scene(&self) -> Option<String> {
        let entry = self.descs.get("Speech")?.category_type("Scene")?;
        match &self.custom_scene {
            Some(scene) if entry.categories.iter().any(|name| name == scene) => Some(scene.clone()),
            _ => Some(DEFAULT_SCENE.to_string()),
        }
    }

    pub fn volume_index(&self, attr: &InputAttr) -> String {
        let mut volume = attr.idx_volume;
        if attr.speech_feature_on & 1 != 0 && attr.ipc_path != 0 {
            volume = self.max_volume_levels.saturating_sub(1);
        }
        if volume < self.max_volume_levels {
            format!("{volume}")
        } else {
            "3".to_string()
        }
    }

    pub fn network_name(&self, slot: usize) -> Result<String, Error> {
        self.network_names
            .get(slot)
            .cloned()
            .ok_or_else(|| Error::Param(format!("network slot {slot} is not mapped")))
    }

    pub fn lookup(&self, audio_type: &str, assignments: &[(&str, &str)]) -> Result<i32, Error> {
        let desc = self
            .descs
            .get(audio_type)
            .ok_or_else(|| Error::Param(format!("{audio_type} is not loaded")))?;
        let tree = &self
            .params
            .get(audio_type)
            .ok_or_else(|| Error::Param(format!("{audio_type} is not loaded")))?
            .tree;
        let tokens: Vec<String> = desc
            .category_types
            .iter()
            .filter_map(|entry| {
                assignments
                    .iter()
                    .find(|(name, _)| *name == entry.name)
                    .map(|(_, value)| entry.canonical(value))
            })
            .collect();
        let exact = tokens.join(",");
        if let Some(id) = tree.get(&exact) {
            return Ok(*id);
        }
        let count = tokens.len();
        for width in (1..count).rev() {
            let mut indices: Vec<usize> = (0..width).collect();
            loop {
                let key = indices
                    .iter()
                    .map(|index| tokens[*index].as_str())
                    .collect::<Vec<&str>>()
                    .join(",");
                if let Some(id) = tree.get(&key) {
                    return Ok(*id);
                }
                if !next_combination(&mut indices, count) {
                    break;
                }
            }
        }
        if let Some(id) = tree.get("") {
            return Ok(*id);
        }
        Err(Error::Lookup(format!("{audio_type} {exact}")))
    }

    pub fn values(&self, audio_type: &str, param_id: i32, name: &str) -> Result<Vec<u16>, Error> {
        let desc = self
            .descs
            .get(audio_type)
            .ok_or_else(|| Error::Param(format!("{audio_type} is not loaded")))?;
        if !desc.is_ushort_array(name) {
            return Err(Error::Param(format!(
                "{audio_type} {name} is not a ushort_array"
            )));
        }
        let unit = self
            .params
            .get(audio_type)
            .ok_or_else(|| Error::Param(format!("{audio_type} is not loaded")))?
            .units
            .get(&param_id)
            .ok_or_else(|| Error::Param(format!("{audio_type} has no param_id {param_id}")))?;
        let text = unit.get(name).ok_or_else(|| {
            Error::Param(format!("{audio_type} param_id {param_id} lacks {name}"))
        })?;
        xml::parse_ushort_array(text)
    }

    pub fn build_into(
        &self,
        md_version: u32,
        attr: &InputAttr,
        parser_count: u8,
        out: &mut [u8],
    ) -> Result<usize, Error> {
        packer::build_into(self, md_version, attr, parser_count, out)
    }

    pub fn build(
        &self,
        md_version: u32,
        attr: &InputAttr,
        parser_count: u8,
    ) -> Result<Vec<u8>, Error> {
        let mut out = vec![0u8; BUFFER_SIZE];
        self.build_into(md_version, attr, parser_count, &mut out)?;
        Ok(out)
    }

    fn resolve_network_names(&self) -> Result<Vec<String>, Error> {
        let networks = self.categories("SpeechNetwork", "Network")?;
        if networks.is_empty() {
            return Err(Error::Param("SpeechNetwork declares no networks".into()));
        }
        let mut supported = Vec::with_capacity(networks.len());
        for network in &networks {
            let unit = self.lookup("SpeechNetwork", &[("Network", network.as_str())])?;
            let values = self.values("SpeechNetwork", unit, "speech_network_support")?;
            supported.push(values.first().copied().unwrap_or(0));
        }
        Ok((0..NETWORK_BITS)
            .map(|bit| {
                let mask = 1u16 << bit;
                let chosen = supported
                    .iter()
                    .position(|support| support & mask != 0)
                    .unwrap_or(0);
                networks[chosen].clone()
            })
            .collect())
    }
}

fn next_combination(indices: &mut [usize], count: usize) -> bool {
    let width = indices.len();
    if width == 0 || width > count {
        return false;
    }
    for position in (0..width).rev() {
        if indices[position] < count - width + position {
            indices[position] += 1;
            for next in position + 1..width {
                indices[next] = indices[next - 1] + 1;
            }
            return true;
        }
    }
    false
}

#[derive(Debug)]
struct CachedParser {
    dir: PathBuf,
    parser: SpeechParser,
    counter: u8,
}

static PARSER_CACHE: Mutex<Option<CachedParser>> = Mutex::new(None);

pub fn reset_cache() {
    let mut guard = PARSER_CACHE
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    *guard = None;
}

pub fn build_from_dir(
    dir: &Path,
    md_version: u32,
    attr: &InputAttr,
    out: &mut [u8],
) -> Result<usize, Error> {
    let mut guard = PARSER_CACHE
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    let stale = match guard.as_ref() {
        Some(cached) => cached.dir.as_path() != dir,
        None => true,
    };
    if stale {
        let counter = guard.as_ref().map_or(0, |cached| cached.counter);
        let parser = SpeechParser::load_from_dir(dir)?;
        *guard = Some(CachedParser {
            dir: dir.to_path_buf(),
            parser,
            counter,
        });
    }
    let cached = guard
        .as_mut()
        .ok_or_else(|| Error::Param("the parser cache is empty".into()))?;
    let written = cached
        .parser
        .build_into(md_version, attr, cached.counter, out)?;
    cached.counter = cached.counter.wrapping_add(1);
    Ok(written)
}

#[cfg(test)]
mod tests;
