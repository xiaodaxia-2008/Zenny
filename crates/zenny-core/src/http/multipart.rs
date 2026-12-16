//! Strict multipart/form-data parsing, ported from `src/core/multipart.cpp`.
//!
//! The C++ server parses multipart itself instead of trusting a framework
//! parser, with explicit limits and a bounded set of accepted dispositions.
//! This port keeps the same algorithm and error strings.

/// One part of a multipart body.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct MultipartField {
    pub name: String,
    pub file_name: String,
    pub content_type: String,
    pub data: Vec<u8>,
}

/// Extracts the boundary from a `Content-Type` header value.
pub fn multipart_boundary(content_type: &str) -> Result<String, String> {
    fn trim(value: &str) -> &str {
        value.trim_matches(|c| c == ' ' || c == '\t')
    }
    let mut rest = content_type;
    let mut separator = rest.find(';');
    let media_type = trim(separator.map_or(rest, |index| &rest[..index]));
    if !media_type.eq_ignore_ascii_case("multipart/form-data") {
        return Err("expected multipart/form-data".to_owned());
    }
    let mut boundary = String::new();
    while let Some(index) = separator {
        rest = &rest[index + 1..];
        let mut quoted = false;
        let mut next = None;
        for (offset, byte) in rest.bytes().enumerate() {
            if byte == b'"' {
                quoted = !quoted;
            } else if byte == b';' && !quoted {
                next = Some(offset);
                break;
            }
        }
        if quoted {
            return Err("invalid multipart parameter".to_owned());
        }
        separator = next;
        let parameter = trim(next.map_or(rest, |index| &rest[..index]));
        let Some(equal) = parameter.find('=') else {
            continue;
        };
        if !trim(&parameter[..equal]).eq_ignore_ascii_case("boundary") {
            continue;
        }
        if !boundary.is_empty() {
            return Err("duplicate multipart boundary".to_owned());
        }
        let mut value = trim(&parameter[equal + 1..]);
        if value.len() >= 2 && value.starts_with('"') && value.ends_with('"') {
            value = &value[1..value.len() - 1];
        }
        if value.is_empty()
            || value.len() > 70
            || value.ends_with(' ')
            || !value
                .bytes()
                .all(|byte| byte.is_ascii_alphanumeric() || b"'()+_,-./:=? ".contains(&byte))
        {
            return Err("invalid multipart boundary".to_owned());
        }
        boundary = value.to_owned();
    }
    if boundary.is_empty() {
        return Err("missing multipart boundary".to_owned());
    }
    Ok(boundary)
}

/// Parses a multipart body into its fields.
pub fn parse_multipart(body: &[u8], boundary: &str) -> Result<Vec<MultipartField>, String> {
    if body.is_empty()
        || boundary.is_empty()
        || boundary.len() > 70
        || boundary.contains(['\r', '\n'])
    {
        return Err("invalid multipart boundary".to_owned());
    }
    let delimiter = format!("--{boundary}").into_bytes();
    let crlf_delimiter = [b"\r\n".as_slice(), &delimiter].concat();
    let mut position = if body.starts_with(&delimiter) {
        0
    } else {
        match find(body, &crlf_delimiter) {
            Some(index) => index + 2,
            None => return Err("missing multipart boundary".to_owned()),
        }
    };
    position += delimiter.len();
    let mut fields = Vec::new();
    loop {
        let rest = &body[position.min(body.len())..];
        if rest.starts_with(b"--") {
            position += 2;
            if position == body.len() || body[position..].starts_with(b"\r\n") {
                return Ok(fields);
            }
            return Err("invalid multipart ending".to_owned());
        }
        if !rest.starts_with(b"\r\n") {
            return Err("invalid multipart separator".to_owned());
        }
        position += 2;
        let header_end = find(&body[position..], b"\r\n\r\n")
            .map(|index| position + index)
            .ok_or_else(|| "invalid multipart headers".to_owned())?;
        let mut field = MultipartField::default();
        let mut header_position = position;
        while header_position < header_end {
            let mut line_end = find(&body[header_position..], b"\r\n")
                .map(|index| header_position + index)
                .unwrap_or(header_end);
            if line_end > header_end {
                line_end = header_end;
            }
            let line = &body[header_position..line_end];
            if let Some(colon) = line.iter().position(|byte| *byte == b':') {
                let key = String::from_utf8_lossy(&line[..colon]).to_ascii_lowercase();
                let value = &line[colon + 1..];
                let value = match value
                    .iter()
                    .position(|byte| *byte != b' ' && *byte != b'\t')
                {
                    Some(start) => &value[start..],
                    None => &[],
                };
                if key == "content-type" {
                    field.content_type = String::from_utf8_lossy(value).into_owned();
                }
                if key == "content-disposition" {
                    parse_disposition(&String::from_utf8_lossy(value), &mut field);
                }
            }
            header_position = line_end + 2;
        }
        let data_start = header_end + 4;
        let marker = [b"\r\n".as_slice(), &delimiter].concat();
        let mut next = find(&body[data_start..], &marker).map(|index| data_start + index);
        while let Some(index) = next {
            let after = index + marker.len();
            let suffix = body.get(after..).unwrap_or_default();
            let suffix = &suffix[..suffix.len().min(2)];
            if suffix == b"\r\n"
                || (suffix == b"--"
                    && (after + 2 == body.len() || body[after + 2..].starts_with(b"\r\n")))
            {
                break;
            }
            next = find(&body[index + 2..], &marker).map(|found| index + 2 + found);
        }
        let Some(index) = next else {
            return Err("missing closing multipart boundary".to_owned());
        };
        field.data = body[data_start..index].to_vec();
        fields.push(field);
        position = index + marker.len();
    }
}

fn parse_disposition(value: &str, field: &mut MultipartField) {
    let mut rest = value;
    let mut parameter = rest.find(';');
    while let Some(index) = parameter {
        rest = &rest[index + 1..];
        let next = next_unquoted_semicolon(rest);
        let part = rest[..next.unwrap_or(rest.len())].trim_matches(|c| c == ' ' || c == '\t');
        if let Some(equal) = part.find('=')
            && part.len() >= equal + 3
            && part.as_bytes()[equal + 1] == b'"'
            && part.ends_with('"')
        {
            let value = &part[equal + 2..part.len() - 1];
            match &part[..equal] {
                "name" => field.name = value.to_owned(),
                "filename" => field.file_name = value.to_owned(),
                _ => {}
            }
        }
        parameter = next;
    }
}

fn next_unquoted_semicolon(value: &str) -> Option<usize> {
    let mut quoted = false;
    for (index, byte) in value.bytes().enumerate() {
        if byte == b'"' {
            quoted = !quoted;
        }
        if byte == b';' && !quoted {
            return Some(index);
        }
    }
    None
}

fn find(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    if needle.is_empty() || haystack.len() < needle.len() {
        return None;
    }
    haystack
        .windows(needle.len())
        .position(|window| window == needle)
}

#[cfg(test)]
mod tests {
    use super::{multipart_boundary, parse_multipart};

    fn body(boundary: &str) -> Vec<u8> {
        [
            format!("--{boundary}\r\n"),
            "Content-Disposition: form-data; name=\"response_format\"\r\n\r\n".to_owned(),
            "verbose_json\r\n".to_owned(),
            format!("--{boundary}\r\n"),
            "Content-Disposition: form-data; name=\"file\"; filename=\"speech.wav\"\r\n".to_owned(),
            "Content-Type: audio/wav\r\n\r\n".to_owned(),
        ]
        .concat()
        .into_bytes()
        .into_iter()
        .chain([0u8, 1, 2, 3])
        .chain(format!("\r\n--{boundary}--\r\n").into_bytes())
        .collect()
    }

    #[test]
    fn extracts_a_boundary() {
        assert_eq!(
            multipart_boundary("multipart/form-data; boundary=abc123").unwrap(),
            "abc123"
        );
        assert_eq!(
            multipart_boundary("Multipart/Form-Data; Boundary=\"quoted\"").unwrap(),
            "quoted"
        );
        assert_eq!(
            multipart_boundary("application/json").unwrap_err(),
            "expected multipart/form-data"
        );
        assert_eq!(
            multipart_boundary("multipart/form-data").unwrap_err(),
            "missing multipart boundary"
        );
    }

    #[test]
    fn parses_fields_and_binary_data() {
        let fields = parse_multipart(&body("xyz"), "xyz").unwrap();
        assert_eq!(fields.len(), 2);
        assert_eq!(fields[0].name, "response_format");
        assert_eq!(fields[0].data, b"verbose_json");
        assert_eq!(fields[1].name, "file");
        assert_eq!(fields[1].file_name, "speech.wav");
        assert_eq!(fields[1].content_type, "audio/wav");
        assert_eq!(fields[1].data, vec![0, 1, 2, 3]);
    }

    #[test]
    fn rejects_truncated_bodies() {
        let truncated = b"--xyz\r\nContent-Disposition: form-data; name=\"file\"\r\n\r\ndata";
        assert_eq!(
            parse_multipart(truncated, "xyz").unwrap_err(),
            "missing closing multipart boundary"
        );
        assert_eq!(
            parse_multipart(b"", "xyz").unwrap_err(),
            "invalid multipart boundary"
        );
    }
}
