// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0
use crate::Error;
use std::collections::{BTreeMap, BTreeSet};

pub const MAX_DEPTH: usize = 64;
pub const MAX_CATEGORY_TYPES: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TagKind {
    Open,
    Close,
    Empty,
}

#[derive(Clone, Copy, Debug)]
pub struct Tag<'a> {
    pub name: &'a str,
    pub kind: TagKind,
    attributes: &'a str,
}

impl<'a> Tag<'a> {
    pub fn attr(&self, wanted: &str) -> Option<&'a str> {
        let data = self.attributes.as_bytes();
        let mut index = 0usize;
        while index < data.len() {
            while index < data.len() && data[index].is_ascii_whitespace() {
                index += 1;
            }
            if index >= data.len() {
                return None;
            }
            let key_start = index;
            while index < data.len() && !data[index].is_ascii_whitespace() && data[index] != b'=' {
                index += 1;
            }
            if key_start == index {
                return None;
            }
            let key = &self.attributes[key_start..index];
            while index < data.len() && data[index].is_ascii_whitespace() {
                index += 1;
            }
            if index >= data.len() || data[index] != b'=' {
                return None;
            }
            index += 1;
            while index < data.len() && data[index].is_ascii_whitespace() {
                index += 1;
            }
            if index >= data.len() || (data[index] != b'"' && data[index] != b'\'') {
                return None;
            }
            let quote = data[index];
            index += 1;
            let value_start = index;
            while index < data.len() && data[index] != quote {
                index += 1;
            }
            if index >= data.len() {
                return None;
            }
            let value = &self.attributes[value_start..index];
            index += 1;
            if key == wanted {
                return Some(value);
            }
        }
        None
    }
}

pub struct Scanner<'a> {
    input: &'a str,
    cursor: usize,
    stack: Vec<&'a str>,
}

fn find_sub(data: &[u8], from: usize, needle: &[u8]) -> Option<usize> {
    if needle.is_empty() || data.len() < needle.len() {
        return None;
    }
    (from..=data.len() - needle.len()).find(|&start| &data[start..start + needle.len()] == needle)
}

fn is_name_end(byte: u8) -> bool {
    byte.is_ascii_whitespace() || byte == b'/' || byte == b'>'
}

impl<'a> Scanner<'a> {
    pub fn new(input: &'a str) -> Self {
        Scanner {
            input,
            cursor: 0,
            stack: Vec::new(),
        }
    }

    pub fn ancestor(&self, levels_up: usize) -> Option<&'a str> {
        let depth = self.stack.len();
        if levels_up >= depth {
            return None;
        }
        Some(self.stack[depth - 1 - levels_up])
    }

    pub fn finish(&self) -> Result<(), Error> {
        if self.stack.is_empty() {
            Ok(())
        } else {
            Err(Error::Xml(format!(
                "unclosed element <{}>",
                self.stack[self.stack.len() - 1]
            )))
        }
    }

    pub fn next_tag(&mut self) -> Result<Option<Tag<'a>>, Error> {
        let data = self.input.as_bytes();
        loop {
            let mut index = self.cursor;
            while index < data.len() && data[index] != b'<' {
                index += 1;
            }
            if index >= data.len() {
                self.cursor = data.len();
                return Ok(None);
            }
            index += 1;
            if index >= data.len() {
                return Err(Error::Xml("truncated markup".into()));
            }
            if data[index] == b'?' {
                let end = find_sub(data, index + 1, b"?>")
                    .ok_or_else(|| Error::Xml("unterminated declaration".into()))?;
                self.cursor = end + 2;
                continue;
            }
            if data[index] == b'!' {
                let rest = &data[index..];
                if rest.starts_with(b"!--") {
                    let end = find_sub(data, index + 3, b"-->")
                        .ok_or_else(|| Error::Xml("unterminated comment".into()))?;
                    self.cursor = end + 3;
                    continue;
                }
                if rest.starts_with(b"![CDATA[") {
                    let end = find_sub(data, index + 8, b"]]>")
                        .ok_or_else(|| Error::Xml("unterminated character data".into()))?;
                    self.cursor = end + 3;
                    continue;
                }
                let end = find_sub(data, index, b">")
                    .ok_or_else(|| Error::Xml("unterminated directive".into()))?;
                self.cursor = end + 1;
                continue;
            }
            let closing = data[index] == b'/';
            if closing {
                index += 1;
            }
            let name_start = index;
            while index < data.len() && !is_name_end(data[index]) {
                index += 1;
            }
            if name_start == index {
                return Err(Error::Xml("empty element name".into()));
            }
            let name = &self.input[name_start..index];
            let attributes_start = index;
            let mut quote = 0u8;
            while index < data.len() {
                let byte = data[index];
                if quote != 0 {
                    if byte == quote {
                        quote = 0;
                    }
                } else if byte == b'"' || byte == b'\'' {
                    quote = byte;
                } else if byte == b'>' {
                    break;
                }
                index += 1;
            }
            if index >= data.len() {
                return Err(Error::Xml(format!("unterminated element <{name}>")));
            }
            let mut attributes_end = index;
            let mut kind = if closing {
                TagKind::Close
            } else {
                TagKind::Open
            };
            if !closing && attributes_end > attributes_start && data[attributes_end - 1] == b'/' {
                attributes_end -= 1;
                kind = TagKind::Empty;
            }
            self.cursor = index + 1;
            match kind {
                TagKind::Open => {
                    if self.stack.len() >= MAX_DEPTH {
                        return Err(Error::Xml(format!(
                            "<{name}> nests deeper than {MAX_DEPTH} elements"
                        )));
                    }
                    self.stack.push(name);
                }
                TagKind::Close => match self.stack.pop() {
                    Some(open) if open == name => (),
                    Some(open) => {
                        return Err(Error::Xml(format!("</{name}> closes <{open}>")));
                    }
                    None => return Err(Error::Xml(format!("stray </{name}>"))),
                },
                TagKind::Empty => (),
            }
            return Ok(Some(Tag {
                name,
                kind,
                attributes: &self.input[attributes_start..attributes_end],
            }));
        }
    }
}

#[derive(Clone, Debug, Default)]
pub struct CategoryType {
    pub name: String,
    pub categories: Vec<String>,
    pub aliases: BTreeMap<String, String>,
    pub first_group_len: usize,
}

impl CategoryType {
    pub fn canonical(&self, value: &str) -> String {
        match self.aliases.get(value) {
            Some(name) => name.clone(),
            None => value.to_string(),
        }
    }
}

#[derive(Clone, Debug, Default)]
pub struct ParamUnitDesc {
    pub category_types: Vec<CategoryType>,
    pub param_types: BTreeMap<String, String>,
}

impl ParamUnitDesc {
    pub fn category_type(&self, name: &str) -> Option<&CategoryType> {
        self.category_types.iter().find(|entry| entry.name == name)
    }

    pub fn is_ushort_array(&self, param: &str) -> bool {
        self.param_types
            .get(param)
            .is_some_and(|kind| kind == "ushort_array")
    }
}

#[derive(Clone, Debug, Default)]
pub struct AudioParam {
    pub tree: BTreeMap<String, i32>,
    pub units: BTreeMap<i32, BTreeMap<String, String>>,
}

pub fn feature_enabled(options: &BTreeMap<String, String>, option: &str) -> bool {
    options.get(option).is_some_and(|value| value == "yes")
}

fn excluded(options: &BTreeMap<String, String>, tag: &Tag<'_>) -> bool {
    match tag.attr("feature_option") {
        Some(option) => !feature_enabled(options, option),
        None => false,
    }
}

pub fn parse_options(xml: &str, out: &mut BTreeMap<String, String>) -> Result<(), Error> {
    let mut scanner = Scanner::new(xml);
    while let Some(tag) = scanner.next_tag()? {
        if tag.name == "Param" && tag.kind != TagKind::Close {
            let name = tag
                .attr("name")
                .ok_or_else(|| Error::Xml("AudioParamOptions Param without a name".into()))?;
            out.insert(
                name.to_string(),
                tag.attr("value").unwrap_or("").to_string(),
            );
        }
    }
    scanner.finish()?;
    Ok(())
}

pub fn parse_param_unit_desc(
    xml: &str,
    options: &BTreeMap<String, String>,
) -> Result<ParamUnitDesc, Error> {
    let mut desc = ParamUnitDesc::default();
    let mut scanner = Scanner::new(xml);
    let mut in_type_list = false;
    let mut current: Option<CategoryType> = None;
    let mut seen: BTreeSet<&str> = BTreeSet::new();
    let mut group_index = 0usize;
    let mut group_excluded = false;
    let mut in_group = false;
    while let Some(tag) = scanner.next_tag()? {
        match (tag.name, tag.kind) {
            ("CategoryTypeList", TagKind::Open) => in_type_list = true,
            ("CategoryTypeList", TagKind::Close) => in_type_list = false,
            ("CategoryType", TagKind::Open) | ("CategoryType", TagKind::Empty) => {
                if !in_type_list {
                    continue;
                }
                let name = tag
                    .attr("name")
                    .ok_or_else(|| Error::Xml("CategoryType without a name".into()))?;
                if !seen.insert(name) {
                    return Err(Error::Xml(format!("CategoryType {name} is declared twice")));
                }
                if seen.len() > MAX_CATEGORY_TYPES {
                    return Err(Error::Xml(format!(
                        "more than {MAX_CATEGORY_TYPES} CategoryType entries"
                    )));
                }
                group_index = 0;
                in_group = false;
                group_excluded = false;
                if excluded(options, &tag) {
                    current = None;
                    continue;
                }
                current = Some(CategoryType {
                    name: name.to_string(),
                    ..CategoryType::default()
                });
                if tag.kind == TagKind::Empty {
                    if let Some(entry) = current.take() {
                        desc.category_types.push(entry);
                    }
                }
            }
            ("CategoryType", TagKind::Close) => {
                if let Some(mut entry) = current.take() {
                    if group_index == 0 {
                        entry.first_group_len = entry.categories.len();
                    }
                    desc.category_types.push(entry);
                }
            }
            ("CategoryGroup", TagKind::Open) => {
                in_group = true;
                group_excluded = excluded(options, &tag);
                if !group_excluded {
                    group_index += 1;
                }
            }
            ("CategoryGroup", TagKind::Close) => {
                in_group = false;
                group_excluded = false;
            }
            ("Category", TagKind::Open) | ("Category", TagKind::Empty) => {
                let Some(entry) = current.as_mut() else {
                    continue;
                };
                if group_excluded || excluded(options, &tag) {
                    continue;
                }
                let name = tag
                    .attr("name")
                    .ok_or_else(|| Error::Xml("Category without a name".into()))?;
                entry.categories.push(name.to_string());
                if in_group && group_index == 1 {
                    entry.first_group_len += 1;
                }
                if let Some(aliases) = tag.attr("alias") {
                    for alias in aliases.split(',').filter(|item| !item.is_empty()) {
                        entry.aliases.insert(alias.to_string(), name.to_string());
                    }
                }
            }
            ("Param", TagKind::Open) | ("Param", TagKind::Empty) => {
                if scanner.ancestor(usize::from(tag.kind == TagKind::Open)) != Some("ParamUnit") {
                    continue;
                }
                let name = tag
                    .attr("name")
                    .ok_or_else(|| Error::Xml("ParamUnitDesc Param without a name".into()))?;
                let kind = tag.attr("type").unwrap_or("");
                desc.param_types.insert(name.to_string(), kind.to_string());
            }
            _ => (),
        }
    }
    scanner.finish()?;
    if desc.category_types.is_empty() {
        return Err(Error::Xml(
            "ParamUnitDesc without a CategoryTypeList".into(),
        ));
    }
    Ok(desc)
}

pub fn parse_audio_param(xml: &str) -> Result<AudioParam, Error> {
    let mut param = AudioParam::default();
    let mut scanner = Scanner::new(xml);
    let mut in_tree = false;
    let mut unit: Option<i32> = None;
    while let Some(tag) = scanner.next_tag()? {
        match (tag.name, tag.kind) {
            ("ParamTree", TagKind::Open) => in_tree = true,
            ("ParamTree", TagKind::Close) => in_tree = false,
            ("ParamUnit", TagKind::Open) | ("ParamUnit", TagKind::Empty) => {
                let id = tag
                    .attr("param_id")
                    .ok_or_else(|| Error::Xml("ParamUnit without a param_id".into()))?;
                let id: i32 = id
                    .trim()
                    .parse()
                    .map_err(|_| Error::Xml(format!("param_id {id} is not an integer")))?;
                param.units.entry(id).or_default();
                unit = if tag.kind == TagKind::Open {
                    Some(id)
                } else {
                    None
                };
            }
            ("ParamUnit", TagKind::Close) => unit = None,
            ("Param", TagKind::Open) | ("Param", TagKind::Empty) => {
                if in_tree {
                    let path = tag.attr("path").unwrap_or("");
                    let id = tag
                        .attr("param_id")
                        .ok_or_else(|| Error::Xml("ParamTree entry without a param_id".into()))?;
                    let id: i32 = id
                        .trim()
                        .parse()
                        .map_err(|_| Error::Xml(format!("param_id {id} is not an integer")))?;
                    param.tree.insert(path.to_string(), id);
                } else if let Some(id) = unit {
                    let name = tag
                        .attr("name")
                        .ok_or_else(|| Error::Xml("ParamUnit Param without a name".into()))?;
                    let value = tag.attr("value").unwrap_or("");
                    param
                        .units
                        .entry(id)
                        .or_default()
                        .insert(name.to_string(), value.to_string());
                }
            }
            _ => (),
        }
    }
    scanner.finish()?;
    if param.tree.is_empty() {
        return Err(Error::Xml("AudioParam without a ParamTree".into()));
    }
    Ok(param)
}

pub fn parse_ushort_array(text: &str) -> Result<Vec<u16>, Error> {
    let trimmed = text.trim();
    if trimmed.is_empty() {
        return Ok(Vec::new());
    }
    let mut out = Vec::new();
    for field in trimmed.split(',') {
        let field = field.trim();
        if field.is_empty() {
            return Err(Error::Xml("empty element in a ushort_array".into()));
        }
        out.push(parse_ushort(field)?);
    }
    Ok(out)
}

fn parse_ushort(field: &str) -> Result<u16, Error> {
    let (negative, body) = match field.strip_prefix('-') {
        Some(rest) => (true, rest.trim_start()),
        None => (false, field.strip_prefix('+').unwrap_or(field).trim_start()),
    };
    let (digits, radix) = match body.strip_prefix("0x").or_else(|| body.strip_prefix("0X")) {
        Some(hex) => (hex, 16),
        None => (body, 10),
    };
    if digits.is_empty() || digits.bytes().any(|byte| byte == b'-' || byte == b'+') {
        return Err(Error::Xml(format!("{field} is not a ushort_array element")));
    }
    let magnitude = u64::from_str_radix(digits, radix)
        .map_err(|_| Error::Xml(format!("{field} is not a ushort_array element")))?;
    let value = magnitude as u16;
    Ok(if negative {
        value.wrapping_neg()
    } else {
        value
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn scanner_reports_kinds_and_attributes() {
        let mut scanner = Scanner::new(
            "<?xml version=\"1.0\"?><!-- note --><Root a='1'><Leaf name=\"x/y\"/></Root>",
        );
        let root = scanner.next_tag().unwrap().unwrap();
        assert_eq!(root.name, "Root");
        assert_eq!(root.kind, TagKind::Open);
        assert_eq!(root.attr("a"), Some("1"));
        let leaf = scanner.next_tag().unwrap().unwrap();
        assert_eq!(leaf.kind, TagKind::Empty);
        assert_eq!(leaf.attr("name"), Some("x/y"));
        assert_eq!(scanner.ancestor(0), Some("Root"));
        let close = scanner.next_tag().unwrap().unwrap();
        assert_eq!(close.kind, TagKind::Close);
        assert!(scanner.next_tag().unwrap().is_none());
        scanner.finish().unwrap();
    }

    #[test]
    fn scanner_rejects_truncated_markup() {
        for broken in [
            "<?>",
            "<Root><Leaf name=\"x",
            "<Root><!-- open",
            "<Root>",
            "<Root></Leaf>",
            "</Root>",
            "<Root><Leaf name=\"x\">",
        ] {
            let mut scanner = Scanner::new(broken);
            let outcome = loop {
                match scanner.next_tag() {
                    Ok(Some(_)) => (),
                    Ok(None) => break scanner.finish(),
                    Err(error) => break Err(error),
                }
            };
            assert!(outcome.is_err(), "{broken} parsed as well formed");
        }
    }

    #[test]
    fn ushort_arrays_accept_hex_and_decimal() {
        assert_eq!(
            parse_ushort_array("0x0,0xDABD,12,-1,0X10").unwrap(),
            vec![0x0000, 0xDABD, 12, 0xFFFF, 0x0010]
        );
        assert!(parse_ushort_array("").unwrap().is_empty());
        assert!(parse_ushort_array("1,,2").is_err());
        assert!(parse_ushort_array("0xZZ").is_err());
    }
}
