//! Tool schemas for the assistant chat loop, ported from `llm_service.cpp`.
//!
//! The model may call three tools: read the application state, search the
//! recognition history and update the configuration.

use serde_json::{Value, json};

/// OpenAI-compatible `tools` array offered to the model.
pub fn chat_tools() -> Value {
    json!([
        {
            "type": "function",
            "function": {
                "name": "get_app_state",
                "description": "Read Zenny's current settings and application state.",
                "parameters": {"type": "object", "properties": {}},
            }
        },
        {
            "type": "function",
            "function": {
                "name": "search_history",
                "description": "Search or browse Zenny's voice recognition history (newest first). Omit or pass an empty query to list recent entries.",
                "parameters": {
                    "type": "object",
                    "properties": {
                        "query": {"type": "string"},
                        "offset": {"type": "integer", "minimum": 0},
                        "limit": {"type": "integer", "minimum": 1, "maximum": 200},
                    },
                    "additionalProperties": false,
                }
            }
        },
        {
            "type": "function",
            "function": {
                "name": "update_config",
                "description": "Update one or more Zenny settings. Only change settings explicitly requested by the user.",
                "parameters": {
                    "type": "object",
                    "properties": {
                        "language": {"type": "string", "enum": ["system", "zh", "en"]},
                        "theme": {"type": "string", "enum": ["system", "light", "dark"]},
                        "activeMode": {"type": "string", "enum": ["asr_only", "asr_llm", "asr_llm_ocr"]},
                        "triggerHotkey": {"type": "string"},
                        "revisionHotkey": {"type": "string"},
                        "useClipboard": {"type": "boolean"},
                        "copyToClipboard": {"type": "boolean"},
                        "restoreClipboard": {"type": "boolean"},
                        "startMinimized": {"type": "boolean"},
                        "ocrEnglishWordsOnly": {"type": "boolean"},
                        "pasteDelayMs": {"type": "integer", "minimum": 0, "maximum": 5000},
                        "overlayOpacity": {"type": "number", "minimum": 0.1, "maximum": 1.0},
                        "asrProviderId": {"type": "string"},
                        "llmProviderId": {"type": "string"},
                        "llmSystemPrompt": {"type": "string"},
                        "llmUserPrompt": {"type": "string"},
                        "ttsProvider": {"type": "string", "enum": ["edge", "melo"]},
                        "ttsEdgeVoice": {"type": "string"},
                        "hotwords": {"type": "array", "items": {"type": "string"}},
                        "regexReplacements": {
                            "type": "array",
                            "items": {
                                "type": "object",
                                "properties": {
                                    "pattern": {"type": "string"},
                                    "replacement": {"type": "string"},
                                },
                                "required": ["pattern", "replacement"],
                                "additionalProperties": false,
                            },
                        },
                    },
                    "additionalProperties": false,
                }
            }
        }
    ])
}

/// Names of the tools the loop can execute.
pub const TOOL_NAMES: [&str; 3] = ["get_app_state", "search_history", "update_config"];

/// One tool call requested by the model.
#[derive(Debug, Clone, PartialEq)]
pub struct ToolCall {
    /// Provider-assigned id, echoed back in the tool result message.
    pub id: String,
    pub name: String,
    pub arguments: Value,
}

/// Parses `choices[0].message.tool_calls`.
///
/// Arguments arrive as a JSON string from OpenAI-compatible providers, but
/// some send an object already; both are accepted. A message without tool
/// calls yields an empty list.
pub fn parse_tool_calls(message: &Value) -> Result<Vec<ToolCall>, String> {
    let Some(calls) = message.get("tool_calls").and_then(Value::as_array) else {
        return Ok(Vec::new());
    };
    let mut parsed = Vec::with_capacity(calls.len());
    for call in calls {
        let function = call
            .get("function")
            .ok_or_else(|| "tool call has no function".to_owned())?;
        let name = function
            .get("name")
            .and_then(Value::as_str)
            .ok_or_else(|| "tool call has no name".to_owned())?;
        let arguments = match function.get("arguments") {
            Some(Value::String(text)) => serde_json::from_str(text)
                .map_err(|error| format!("invalid tool arguments: {error}"))?,
            Some(value) => value.clone(),
            None => Value::Object(serde_json::Map::new()),
        };
        parsed.push(ToolCall {
            id: call
                .get("id")
                .and_then(Value::as_str)
                .unwrap_or_default()
                .to_owned(),
            name: name.to_owned(),
            arguments,
        });
    }
    Ok(parsed)
}

#[cfg(test)]
mod tests {
    use super::{TOOL_NAMES, chat_tools};

    #[test]
    fn declares_the_three_tools() {
        let tools = chat_tools();
        let functions = tools.as_array().unwrap();
        assert_eq!(functions.len(), TOOL_NAMES.len());
        let names: Vec<&str> = functions
            .iter()
            .map(|tool| tool["function"]["name"].as_str().unwrap())
            .collect();
        assert_eq!(names, TOOL_NAMES);
        assert_eq!(functions[0]["function"]["parameters"]["type"], "object");
        let history = &functions[1]["function"]["parameters"]["properties"];
        assert_eq!(history["limit"]["maximum"], 200);
        let config = &functions[2]["function"]["parameters"]["properties"];
        assert_eq!(config["theme"]["enum"][2], "dark");
        assert_eq!(
            config["regexReplacements"]["items"]["required"][0],
            "pattern"
        );
    }

    #[test]
    fn parses_tool_calls() {
        let message = serde_json::json!({
            "role": "assistant",
            "content": null,
            "tool_calls": [
                {"id": "call_1", "type": "function", "function": {"name": "get_app_state", "arguments": "{}"}},
                {"id": "call_2", "type": "function", "function": {"name": "update_config", "arguments": "{\"theme\":\"dark\"}"}},
                {"id": "call_3", "type": "function", "function": {"name": "search_history", "arguments": {"query": "rust"}}}
            ]
        });
        let calls = super::parse_tool_calls(&message).unwrap();
        assert_eq!(calls.len(), 3);
        assert_eq!(calls[0].id, "call_1");
        assert_eq!(calls[1].arguments["theme"], "dark");
        assert_eq!(calls[2].arguments["query"], "rust");
        assert!(
            super::parse_tool_calls(&serde_json::json!({"content": "hi"}))
                .unwrap()
                .is_empty()
        );
        let broken =
            serde_json::json!({"tool_calls": [{"function": {"name": "x", "arguments": "{"}}]});
        assert!(super::parse_tool_calls(&broken).is_err());
    }
}
