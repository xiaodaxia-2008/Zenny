//! JSON merge helpers.
//!
//! [`merge_patch`] is RFC 7396 and mirrors `nlohmann::json::merge_patch`, which
//! the C++ store uses to lay a user document over the shipped defaults.
//! [`merge_document`] is the three-way merge behind `ConfigStore::mergeDocument`.

use std::collections::BTreeSet;

use serde_json::{Map, Value};

/// Applies an RFC 7396 JSON Merge Patch to `target` in place.
pub fn merge_patch(target: &mut Value, patch: &Value) {
    match patch {
        Value::Object(patch_object) => {
            if !target.is_object() {
                *target = Value::Object(Map::new());
            }
            let target_object = target
                .as_object_mut()
                .expect("target was just made an object");
            for (key, patch_value) in patch_object {
                if patch_value.is_null() {
                    target_object.remove(key);
                } else {
                    let entry = target_object.entry(key.clone()).or_insert(Value::Null);
                    merge_patch(entry, patch_value);
                }
            }
        }
        value => *target = value.clone(),
    }
}

/// Three-way merge of `local` and `remote` against a common `baseline`.
///
/// A side that did not change since the baseline yields to the other side.
/// Both sides editing the same value differently is a conflict, reported with
/// the JSON pointer of the first offending key (`""` for the root).
pub fn merge_document(
    baseline: Option<&Value>,
    local: Option<&Value>,
    remote: Option<&Value>,
    path: &str,
) -> Result<Option<Value>, String> {
    if local == baseline {
        return Ok(remote.cloned());
    }
    if remote == baseline || local == remote {
        return Ok(local.cloned());
    }
    match (baseline, local, remote) {
        (Some(baseline), Some(local), Some(remote))
            if baseline.is_object() && local.is_object() && remote.is_object() =>
        {
            let mut keys = BTreeSet::new();
            for object in [baseline, local, remote] {
                keys.extend(
                    object
                        .as_object()
                        .expect("checked object")
                        .keys()
                        .map(String::as_str),
                );
            }
            let mut result = Map::new();
            for key in keys {
                let merged = merge_document(
                    baseline.get(key),
                    local.get(key),
                    remote.get(key),
                    &format!("{path}/{key}"),
                )?;
                if let Some(value) = merged {
                    result.insert(key.to_owned(), value);
                }
            }
            Ok(Some(Value::Object(result)))
        }
        _ => Err(format!("configuration conflict at {path}")),
    }
}

#[cfg(test)]
mod tests {
    use serde_json::json;

    use super::{merge_document, merge_patch};

    #[test]
    fn merge_patch_follows_rfc_7396() {
        let mut target = json!({"a": "b", "c": {"d": "e", "f": "g"}});
        merge_patch(&mut target, &json!({"a": "z", "c": {"f": null}, "g": null}));
        assert_eq!(target, json!({"a": "z", "c": {"d": "e"}}));
    }

    #[test]
    fn merge_patch_replaces_non_objects() {
        let mut target = json!([1, 2]);
        merge_patch(&mut target, &json!({"a": 1}));
        assert_eq!(target, json!({"a": 1}));
    }

    #[test]
    fn merge_document_keeps_both_sides() {
        let baseline = json!({"theme": "system", "language": "en"});
        let local = json!({"theme": "dark", "language": "en"});
        let remote = json!({"theme": "system", "language": "zh"});
        let merged =
            merge_document(Some(&baseline), Some(&local), Some(&remote), "").expect("no conflict");
        assert_eq!(merged, Some(json!({"theme": "dark", "language": "zh"})));
    }

    #[test]
    fn merge_document_reports_conflicts_with_a_pointer() {
        let baseline = json!({"settings": {"theme": "system"}});
        let local = json!({"settings": {"theme": "dark"}});
        let remote = json!({"settings": {"theme": "light"}});
        let error = merge_document(Some(&baseline), Some(&local), Some(&remote), "")
            .expect_err("both sides changed the same value");
        assert_eq!(error, "configuration conflict at /settings/theme");
    }
}
